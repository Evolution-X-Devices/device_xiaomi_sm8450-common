/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "UDalsStockModel.h"

#include <json/json.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <memory>
#include <numeric>
#include <sstream>
#include <string_view>
#include <utility>

namespace {

constexpr double kMaxHbmScale = 3.0;
constexpr double kMinCalibrationRatio = 0.5;
constexpr double kMaxCalibrationRatio = 2.0;
constexpr double kMinCalibrationRefFraction = 0.02;
constexpr int32_t kMaxGridDim = 64;
constexpr int32_t kMaxBlockSize = 32;
constexpr int32_t kMaxGridPixels = 512;
constexpr size_t kMaxNetworks = 16;
constexpr size_t kMaxLayers = 8;
constexpr size_t kMaxLayerWidth = 1024;
constexpr size_t kStackLayerWidth = 256;
constexpr size_t kMaxDeadbandTiers = 16;

bool parseJsonString(const std::string& content, Json::Value* value, std::string* error) {
    Json::CharReaderBuilder builder;
    builder["rejectDupKeys"] = true;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    return reader->parse(content.data(), content.data() + content.size(), value, error);
}

bool parseNumberList(const Json::Value& value, std::vector<double>* output) {
    std::vector<double> result;
    if (value.isString()) {
        std::string raw = value.asString();
        while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) {
            raw.pop_back();
        }
        if (!raw.empty() && raw.back() == ',') {
            raw.pop_back();
            while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) {
                raw.pop_back();
            }
            if (!raw.empty() && raw.back() == ',') {
                return false;
            }
        }
        std::istringstream stream(raw);
        std::string column;
        while (std::getline(stream, column, ',')) {
            std::istringstream number(column);
            double v = 0.0;
            if (!(number >> v) || !std::isfinite(v)) {
                return false;
            }
            number >> std::ws;
            if (!number.eof()) {
                return false;
            }
            result.push_back(v);
        }
    } else if (value.isArray()) {
        result.reserve(value.size());
        for (const auto& column : value) {
            if (!column.isNumeric() || !std::isfinite(column.asDouble())) {
                return false;
            }
            result.push_back(column.asDouble());
        }
    } else {
        return false;
    }
    *output = std::move(result);
    return true;
}

bool parseNumbers(const Json::Value& value, size_t count, std::vector<double>* output) {
    std::vector<double> result;
    if (!parseNumberList(value, &result) || result.size() != count) {
        return false;
    }
    *output = std::move(result);
    return true;
}

bool parseChannels(const Json::Value& value, UdalsChannels* output) {
    std::vector<double> values;
    if (!parseNumbers(value, 4, &values)) {
        return false;
    }
    std::copy(values.begin(), values.end(), output->begin());
    return true;
}

bool parseOptionalDouble(const Json::Value& obj, const char* key, double* out) {
    if (!obj.isMember(key)) {
        return true;
    }
    if (!obj[key].isNumeric() || !std::isfinite(obj[key].asDouble())) {
        return false;
    }
    *out = obj[key].asDouble();
    return true;
}

bool parseOptionalBool(const Json::Value& obj, const char* key, bool* out) {
    if (!obj.isMember(key)) {
        return true;
    }
    if (!obj[key].isBool()) {
        return false;
    }
    *out = obj[key].asBool();
    return true;
}

bool parseOptionalNonNegInt(const Json::Value& obj, const char* key, int* out) {
    if (!obj.isMember(key)) {
        return true;
    }
    if (!obj[key].isInt() || obj[key].asInt() < 0) {
        return false;
    }
    *out = obj[key].asInt();
    return true;
}

bool isPersistVersionCalibrated(const Json::Value& obj, const char* key) {
    const char* lookupKey = key;
    if (!obj.isMember(lookupKey)) {
        // Some vendor schemas store "ver" instead of "ver_w" on curve tables.
        if (std::string_view(key) != "ver" && obj.isMember("ver")) {
            lookupKey = "ver";
        } else {
            return true;
        }
    }
    const auto& val = obj[lookupKey];
    if (val.isString()) {
        std::istringstream ss(val.asString());
        int ver = 0;
        if (!(ss >> ver)) {
            return false;
        }
        ss >> std::ws;
        return ss.eof() && ver > 0;
    }
    if (val.isInt()) {
        return val.asInt() > 0;
    }
    return false;
}

bool persistOwnerMatches(const Json::Value& obj, const std::string& configOwner) {
    if (!obj.isMember("owner")) {
        return true;
    }
    if (!obj["owner"].isString()) {
        return false;
    }
    const std::string owner = obj["owner"].asString();
    return owner.empty() || owner == configOwner;
}

}  // namespace

void StockLuxFilter::configure(const StockLuxFilterConfig& config) {
    mConfig = config;
    mConfig.lowLuxWindow = std::min(mConfig.lowLuxWindow, kMaxWindow);
    mConfig.medianWindow = std::min(mConfig.medianWindow, kMaxWindow);
    reset();
}

std::optional<float> StockLuxFilter::apply(float value) {
    if (!std::isfinite(value)) {
        return std::nullopt;
    }
    if (mConfig.lowLuxWindow > 0) {
        if (mLowLux.empty()) {
            mLowLux.push_back(static_cast<double>(value));
        } else {
            const size_t count = mLowLux.size();
            const double mean = std::accumulate(mLowLux.begin(), mLowLux.end(), 0.0) /
                                static_cast<double>(count);
            const double valDouble = static_cast<double>(value);
            // Stock low-lux averaging bands: within 4 lux below 8 lux, or within 8 lux for
            // [8, 20) lux.
            if ((mean < 8.0 && std::abs(valDouble - mean) <= 4.0) ||
                (mean >= 8.0 && mean < 20.0 && std::abs(valDouble - mean) <= 8.0)) {
                if (count == mConfig.lowLuxWindow) {
                    mLowLux.pop_front();
                }
                mLowLux.push_back(valDouble);
                // Average the previous count, excluding the new element until the window is full.
                value = static_cast<float>(
                        std::accumulate(mLowLux.begin(),
                                        mLowLux.begin() + static_cast<std::ptrdiff_t>(count), 0.0) /
                        static_cast<double>(count));
            } else {
                mLowLux.clear();
            }
        }
    }
    if (mConfig.medianWindow > 1) {
        mMedian.push_back(static_cast<double>(value));
        if (mMedian.size() > mConfig.medianWindow) {
            mMedian.pop_front();
        }
        if (mMedian.size() == mConfig.medianWindow) {
            std::array<double, kMaxWindow> sorted{};
            const size_t n = std::min(mMedian.size(), sorted.size());
            std::copy_n(mMedian.begin(), n, sorted.begin());
            const size_t mid = n / 2;
            std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(mid),
                             sorted.begin() + static_cast<std::ptrdiff_t>(n));
            const double median = sorted[mid];
            value = mConfig.truncateMedianToInt ? static_cast<float>(std::trunc(median))
                                                : static_cast<float>(median);
        }
    }
    if (mLastReported && !mConfig.deadbandTiers.empty()) {
        const double previous = static_cast<double>(*mLastReported);
        const double difference = std::abs(static_cast<double>(value) - previous);
        // Suppress exact steady repeats (including 0.0 == 0.0 under strict-less deadband).
        if (difference == 0.0) {
            return std::nullopt;
        }
        double threshold = mConfig.deadbandTiers.back().ratio;
        for (const auto& tier : mConfig.deadbandTiers) {
            if (!tier.below || previous < *tier.below) {
                threshold = tier.ratio;
                break;
            }
        }
        const bool suppressed = mConfig.deadbandStrictLess ? (difference < previous * threshold)
                                                           : (difference <= previous * threshold);
        if (suppressed) {
            return std::nullopt;
        }
    }
    return value;
}

void StockLuxFilter::reset() {
    mLowLux.clear();
    mMedian.clear();
    mLastReported.reset();
}

bool UDalsStockModel::loadFromStrings(const std::string& modelJson, const std::string& configJson,
                                      const std::optional<std::string>& calibrationJson,
                                      std::string* error, std::string* warning) {
    auto setError = [error](const std::string& msg) {
        if (error != nullptr) {
            *error = msg;
        }
    };
    auto appendWarning = [warning](const std::string& msg) {
        if (warning != nullptr) {
            if (!warning->empty()) {
                *warning += "; ";
            }
            *warning += msg;
        }
    };

    // Commit only a complete validated configuration; failed reloads cannot mix profiles.
    UDalsStockModel parsed;
    Json::Value model;
    Json::Value config;
    std::string parseErr;
    if (!parseJsonString(modelJson, &model, &parseErr)) {
        setError("Failed to parse UDALS model JSON: " + parseErr);
        return false;
    }
    if (!parseJsonString(configJson, &config, &parseErr)) {
        setError("Failed to parse light sensor config JSON: " + parseErr);
        return false;
    }

    setError("Invalid UDALS model or calibration");
    const Json::Value& cModel = model;
    const Json::Value& cConfig = config;
    if (!cModel.isObject() || !cConfig.isObject() || !cModel["version"].isInt() ||
        cModel["version"].asInt() != 1 || !cModel["grid"].isInt() ||
        !cModel["block_size"].isInt() || !cModel["gamma"].isNumeric()) {
        return false;
    }

    parsed.mGrid = cModel["grid"].asInt();
    parsed.mBlockSize = cModel["block_size"].asInt();
    if (parsed.mGrid < 1 || parsed.mGrid > kMaxGridDim || parsed.mBlockSize < 1 ||
        parsed.mBlockSize > kMaxBlockSize || parsed.mGrid * parsed.mBlockSize > kMaxGridPixels) {
        return false;
    }

    int msgUnknown1 = 2;
    if (!parseOptionalNonNegInt(cModel, "msg_unknown1", &msgUnknown1)) {
        return false;
    }
    parsed.mDefaultMsgUnknown1 = static_cast<uint32_t>(msgUnknown1);

    const double gamma = cModel["gamma"].asDouble();
    if (!std::isfinite(gamma) || gamma < 1.0 || gamma > 4.0) {
        return false;
    }
    for (size_t i = 0; i < parsed.mGamma.size(); ++i) {
        parsed.mGamma[i] = std::pow(static_cast<double>(i), gamma);
    }

    const size_t gridCells = static_cast<size_t>(parsed.mGrid) * static_cast<size_t>(parsed.mGrid);
    if (!cModel["spatial"].isArray() || cModel["spatial"].size() != 3) {
        return false;
    }
    for (Json::ArrayIndex c = 0; c < 3; ++c) {
        if (!parseNumbers(cModel["spatial"][c], gridCells, &parsed.mSpatial[c])) {
            return false;
        }
        for (double w : parsed.mSpatial[c]) {
            if (w < 0.0) {
                return false;
            }
        }
    }

    if (!cConfig["Als"].isObject()) {
        return false;
    }
    const auto& als = cConfig["Als"];
    if (!als["panel_Info_cali_ori"].isObject() || !als["channel_coef"].isObject() ||
        !als["cwbInfo"].isObject() || !als["panel_Info_cali_ori"]["owner"].isString() ||
        !als["channel_coef"]["owner"].isString()) {
        return false;
    }

    const std::string configOwner = als["panel_Info_cali_ori"]["owner"].asString();
    if (configOwner.empty() || als["channel_coef"]["owner"].asString() != configOwner) {
        return false;
    }
    if (cModel.isMember("sensor_owner")) {
        if (!cModel["sensor_owner"].isString() ||
            cModel["sensor_owner"].asString() != configOwner) {
            return false;
        }
    }
    parsed.mSensorOwner = configOwner;

    std::vector<double> center;
    std::vector<double> radii;
    if (!parseNumbers(als["cwbInfo"]["Center"], 2, &center) ||
        !parseNumbers(als["cwbInfo"]["Radius"], 3, &radii)) {
        return false;
    }

    const int32_t gridSize = parsed.mGrid * parsed.mBlockSize;
    if (radii[2] != std::floor(radii[2]) || radii[2] * 2.0 + 1.0 != static_cast<double>(gridSize) ||
        radii[0] <= 0.0 || radii[1] <= radii[0] || radii[2] <= radii[1]) {
        return false;
    }
    if (center[0] != std::floor(center[0]) || center[1] != std::floor(center[1]) ||
        center[0] < radii[2] || center[1] < radii[2] || center[0] > 8192.0 || center[1] > 8192.0) {
        return false;
    }

    const int32_t gridLeft = static_cast<int32_t>(center[0] - radii[2]);
    const int32_t gridTop = static_cast<int32_t>(center[1] - radii[2]);
    // Align CWB ROI to an even origin with dimensions rounded to multiples of 8 pixels (96x96
    // for 95x95 stock grids; gralloc separately aligns linear RGBA_8888 row stride to 256 bytes).
    const int32_t roiLeft = gridLeft & ~1;
    const int32_t roiTop = gridTop & ~1;
    const int32_t roiWidth = (gridLeft + gridSize - roiLeft + 7) & ~7;
    const int32_t roiHeight = (gridTop + gridSize - roiTop + 7) & ~7;
    parsed.mGeometry = {
            .gridLeft = gridLeft,
            .gridTop = gridTop,
            .gridWidth = gridSize,
            .gridHeight = gridSize,
            .roiLeft = roiLeft,
            .roiTop = roiTop,
            .roiRight = roiLeft + roiWidth,
            .roiBottom = roiTop + roiHeight,
    };

    if (!parseNumberList(als["channel_coef"]["coef_data"], &parsed.mCoefficients) ||
        parsed.mCoefficients.size() < 5) {
        return false;
    }

    auto parseCurve = [](const Json::Value& value, Curve* output) {
        if (!value.isArray() || value.size() < 2 || value.size() > 256) {
            return false;
        }
        Curve result;
        result.reserve(value.size());
        for (const auto& row : value) {
            std::vector<double> columns;
            // Xiaomi SM8450 panels use 12-bit DBV (0..4095).
            if (!parseNumbers(row, 5, &columns) || columns[0] < 0.0 || columns[0] > 4095.0 ||
                columns[0] != std::floor(columns[0]) ||
                (!result.empty() && static_cast<int>(columns[0]) <= result.back().dbv)) {
                return false;
            }
            Point point{static_cast<int>(columns[0]), {}};
            for (size_t i = 0; i < 4; ++i) {
                if (columns[i + 1] < 0.0) {
                    return false;
                }
                point.channels[i] = columns[i + 1];
            }
            result.push_back(point);
        }
        *output = std::move(result);
        return true;
    };

    if (!parseCurve(als["panel_Info_cali_ori"]["data_w"], &parsed.mOriginal)) {
        return false;
    }
    parsed.mNormalMaxDbv = parsed.mOriginal.back().dbv;
    if (model.isMember("normal_max_dbv")) {
        if (!model["normal_max_dbv"].isInt()) {
            return false;
        }
        const int normalMaxDbv = model["normal_max_dbv"].asInt();
        if (normalMaxDbv <= 0 || normalMaxDbv > parsed.mOriginal.back().dbv) {
            return false;
        }
        parsed.mNormalMaxDbv = normalMaxDbv;
    }

    // Per-unit persist calibration is optional; validate each section independently so a single
    // malformed table warns and skips only that section instead of discarding valid calibration.
    if (calibrationJson) {
        Json::Value calibration;
        std::string calErr;
        if (!parseJsonString(*calibrationJson, &calibration, &calErr) || !calibration.isObject() ||
            !calibration["Als"].isObject()) {
            appendWarning("Invalid per-unit calibration JSON" +
                          (calErr.empty() ? "" : (": " + calErr)) + "; using unity calibration");
        } else {
            const Json::Value& cal = calibration["Als"];
            auto getPersistSection = [&](const char* key, const char* verKey,
                                         const char* fallback) -> const Json::Value* {
                if (!cal.isMember(key)) {
                    return nullptr;
                }
                const Json::Value& obj = cal[key];
                if (!obj.isObject()) {
                    appendWarning(std::string("Skipping invalid ") + key + "; using " + fallback);
                    return nullptr;
                }
                if (!isPersistVersionCalibrated(obj, verKey)) {
                    return nullptr;
                }
                if (!persistOwnerMatches(obj, configOwner)) {
                    appendWarning(std::string("Skipping ") + key + ": owner does not match " +
                                  configOwner);
                    return nullptr;
                }
                return &obj;
            };

            if (const Json::Value* obj =
                        getPersistSection("panel_Info_cali", "ver_w", "reference curve")) {
                Curve candidate;
                if (!parseCurve((*obj)["data_w"], &candidate)) {
                    appendWarning("Invalid panel_Info_cali curve; using reference curve");
                } else {
                    if (candidate.size() != parsed.mOriginal.size()) {
                        appendWarning("Per-unit panel_Info_cali size (" +
                                      std::to_string(candidate.size()) +
                                      ") differs from reference (" +
                                      std::to_string(parsed.mOriginal.size()) +
                                      "); interpolating by DBV");
                    }
                    if (std::max(parsed.mOriginal.front().dbv, candidate.front().dbv) >
                        std::min(parsed.mOriginal.back().dbv, candidate.back().dbv)) {
                        appendWarning(
                                "Per-unit panel_Info_cali DBV range does not overlap reference; "
                                "skipping curve scaling");
                    } else {
                        parsed.mCalibrated = std::move(candidate);
                        parsed.mCalMinDbv = computeCalMinDbv(parsed.mOriginal, parsed.mCalibrated);
                    }
                }
            }

            if (const Json::Value* scaleObj =
                        getPersistSection("channel_scale", "ver", "unity scale")) {
                UdalsChannels candidateScale{1.0, 1.0, 1.0, 1.0};
                bool scaleOk = parseChannels((*scaleObj)["scale_data"], &candidateScale);
                for (double scale : candidateScale) {
                    if (scale <= 0.0) {
                        scaleOk = false;
                    }
                }
                if (scaleOk) {
                    parsed.mScale = candidateScale;
                } else {
                    appendWarning("Invalid channel_scale; using unity scale");
                }
            }
        }
    }

    if (!model["input_transform"].isString()) {
        return false;
    }
    const std::string transform = model["input_transform"].asString();
    if (transform == "affine") {
        parsed.mInputTransform = InputTransform::kAffine;
        if (!parseChannels(model["input_offset"], &parsed.mOffset) ||
            !parseChannels(model["input_divisor"], &parsed.mDivisor)) {
            return false;
        }
        for (double divisor : parsed.mDivisor) {
            if (divisor <= 0.0) {
                return false;
            }
        }
    } else if (transform == "log") {
        parsed.mInputTransform = InputTransform::kLog;
    } else {
        return false;
    }

    if (!model["routing"].isString()) {
        return false;
    }
    const std::string routing = model["routing"].asString();
    if (routing == "per_channel") {
        parsed.mRouting = Routing::kPerChannel;
    } else if (routing == "dbv_rules") {
        parsed.mRouting = Routing::kDbvRules;
    } else {
        return false;
    }

    if (!model["networks"].isArray() || model["networks"].empty() ||
        model["networks"].size() > kMaxNetworks) {
        return false;
    }
    if (parsed.mRouting == Routing::kPerChannel && model["networks"].size() != 4) {
        return false;
    }
    const size_t expectedOutputs = (parsed.mRouting == Routing::kPerChannel) ? 1u : 4u;
    bool hasCatchAll = false;
    std::optional<int> prevMaxDbv;
    for (const auto& network : model["networks"]) {
        if (!network.isObject()) {
            return false;
        }
        Network net;
        if (network.isMember("max_dbv") && !network["max_dbv"].isNull()) {
            if (!network["max_dbv"].isInt() || network["max_dbv"].asInt() < 0) {
                return false;
            }
            net.maxDbv = network["max_dbv"].asInt();
        }
        if (parsed.mRouting == Routing::kDbvRules) {
            if (hasCatchAll) {
                return false;
            }
            if (net.maxDbv) {
                if (prevMaxDbv && *net.maxDbv <= *prevMaxDbv) {
                    return false;
                }
                prevMaxDbv = *net.maxDbv;
            } else {
                hasCatchAll = true;
            }
        }
        if (!parseNumbers(network["exponent"], expectedOutputs, &net.exponent) ||
            !parseNumbers(network["divisor"], expectedOutputs, &net.divisor)) {
            return false;
        }
        for (double divisor : net.divisor) {
            if (divisor <= 0.0) {
                return false;
            }
        }
        if (!network["negative"].isString()) {
            return false;
        }
        const std::string negative = network["negative"].asString();
        if (negative == "allow") {
            net.negative = Network::Negative::kAllow;
        } else if (negative == "zero") {
            net.negative = Network::Negative::kZero;
        } else if (negative == "clamp") {
            net.negative = Network::Negative::kClamp;
        } else {
            return false;
        }
        if (!network["layers"].isArray() || network["layers"].empty() ||
            network["layers"].size() > kMaxLayers) {
            return false;
        }
        size_t inputs = 4;
        const Json::ArrayIndex layerCount = network["layers"].size();
        for (Json::ArrayIndex index = 0; index < layerCount; ++index) {
            const auto& layer = network["layers"][index];
            if (!layer.isObject() || !layer["outputs"].isUInt() || !layer["inputs"].isUInt() ||
                layer["inputs"].asUInt() != inputs) {
                return false;
            }
            const size_t width = layer["outputs"].asUInt();
            if (width == 0 || width > kMaxLayerWidth ||
                (index + 1 == layerCount && width != expectedOutputs)) {
                return false;
            }
            Layer dense{width, {}, {}};
            if (!parseNumbers(layer["weights"], inputs * width, &dense.weights) ||
                !parseNumbers(layer["bias"], width, &dense.bias)) {
                return false;
            }
            net.layers.push_back(std::move(dense));
            inputs = width;
        }
        parsed.mNetworks.push_back(std::move(net));
    }
    if (parsed.mRouting == Routing::kDbvRules && !hasCatchAll) {
        return false;
    }

    if (model.isMember("lux")) {
        const auto& lux = model["lux"];
        if (!lux.isObject() || !parseOptionalBool(lux, "coef_scale", &parsed.mLux.coefScale) ||
            !parseOptionalDouble(lux, "divisor", &parsed.mLux.divisor) ||
            !parseOptionalDouble(lux, "saturation_raw", &parsed.mLux.saturationRaw) ||
            !parseOptionalDouble(lux, "saturation_lux", &parsed.mLux.saturationLux) ||
            !parseOptionalNonNegInt(lux, "dbv_offset_above", &parsed.mLux.dbvOffsetAbove) ||
            !parseOptionalDouble(lux, "dbv_offset", &parsed.mLux.dbvOffset) ||
            !parseOptionalDouble(lux, "low_lux_threshold", &parsed.mLux.lowLuxThreshold) ||
            !parseOptionalDouble(lux, "low_lux_offset", &parsed.mLux.lowLuxOffset)) {
            return false;
        }
        if (parsed.mLux.divisor <= 0.0 || parsed.mLux.saturationRaw < 0.0 ||
            parsed.mLux.saturationLux < 0.0 || parsed.mLux.lowLuxThreshold < 0.0) {
            return false;
        }
    }

    if (model.isMember("filter")) {
        const auto& flt = model["filter"];
        if (!flt.isObject()) {
            return false;
        }
        int lowLuxWindow = 0;
        int medianWindow = 0;
        if (!parseOptionalNonNegInt(flt, "low_lux_window", &lowLuxWindow) ||
            !parseOptionalNonNegInt(flt, "median_window", &medianWindow) ||
            !parseOptionalBool(flt, "truncate_median_to_int",
                               &parsed.mFilterConfig.truncateMedianToInt) ||
            !parseOptionalBool(flt, "deadband_strict_less",
                               &parsed.mFilterConfig.deadbandStrictLess)) {
            return false;
        }
        if (static_cast<size_t>(lowLuxWindow) > StockLuxFilter::kMaxWindow ||
            static_cast<size_t>(medianWindow) > StockLuxFilter::kMaxWindow) {
            return false;
        }
        parsed.mFilterConfig.lowLuxWindow = static_cast<size_t>(lowLuxWindow);
        parsed.mFilterConfig.medianWindow = static_cast<size_t>(medianWindow);

        if (flt.isMember("deadband_tiers")) {
            const auto& tiers = flt["deadband_tiers"];
            if (!tiers.isArray() || tiers.size() > kMaxDeadbandTiers) {
                return false;
            }
            for (const auto& tierVal : tiers) {
                if (!tierVal.isObject() || !tierVal["ratio"].isNumeric() ||
                    !std::isfinite(tierVal["ratio"].asDouble()) ||
                    tierVal["ratio"].asDouble() < 0.0) {
                    return false;
                }
                StockLuxFilterConfig::DeadbandTier tier;
                tier.ratio = tierVal["ratio"].asDouble();
                if (tierVal.isMember("below") && !tierVal["below"].isNull()) {
                    if (!tierVal["below"].isNumeric() ||
                        !std::isfinite(tierVal["below"].asDouble()) ||
                        tierVal["below"].asDouble() <= 0.0) {
                        return false;
                    }
                    tier.below = tierVal["below"].asDouble();
                }
                parsed.mFilterConfig.deadbandTiers.push_back(tier);
            }
        }
    }

    const double pixelsPerBlock = static_cast<double>(parsed.mBlockSize * parsed.mBlockSize);
    for (size_t c = 0; c < 3; ++c) {
        const double weightSum =
                std::accumulate(parsed.mSpatial[c].begin(), parsed.mSpatial[c].end(), 0.0);
        parsed.mMaxWhiteRgb[c] = parsed.mGamma[255] * pixelsPerBlock * weightSum;
    }

    parsed.mLoaded = true;
    *this = std::move(parsed);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

std::optional<UdalsChannels> UDalsStockModel::Network::evaluate(const UdalsChannels& input) const {
    size_t maxWidth = input.size();
    for (const auto& layer : layers) {
        maxWidth = std::max(maxWidth, layer.outputs);
    }

    std::array<double, kStackLayerWidth> stackA{};
    std::array<double, kStackLayerWidth> stackB{};
    std::vector<double> heapA;
    std::vector<double> heapB;
    double* cur = stackA.data();
    double* next = stackB.data();
    if (maxWidth > kStackLayerWidth) {
        heapA.resize(maxWidth);
        heapB.resize(maxWidth);
        cur = heapA.data();
        next = heapB.data();
    }

    size_t curSize = input.size();
    std::copy(input.begin(), input.end(), cur);

    for (size_t l = 0; l < layers.size(); ++l) {
        const auto& layer = layers[l];
        const size_t outSize = layer.outputs;
        std::fill_n(next, outSize, 0.0);
        // Unit-stride i-outer / j-inner layout preserves exact per-neuron accumulation order
        // under -ffp-contract=off, skips ReLU zeros losslessly, and vectorizes cleanly on NEON.
        for (size_t i = 0; i < curSize; ++i) {
            const double vi = cur[i];
            if (vi == 0.0) {
                continue;
            }
            const double* row = layer.weights.data() + i * outSize;
            for (size_t j = 0; j < outSize; ++j) {
                next[j] += vi * row[j];
            }
        }
        const bool isLast = (l + 1 == layers.size());
        for (size_t j = 0; j < outSize; ++j) {
            const double sum = next[j] + layer.bias[j];
            if (!std::isfinite(sum)) {
                return std::nullopt;
            }
            next[j] = isLast ? sum : std::max(0.0, sum);
        }
        std::swap(cur, next);
        curSize = outSize;
    }

    UdalsChannels result{};
    for (size_t i = 0; i < curSize; ++i) {
        if (negative == Negative::kZero && cur[i] < 0.0) {
            result[i] = 0.0;
            continue;
        }
        const double output = (std::pow(10.0, exponent[i] - cur[i] / 100.0) - 1.0) / divisor[i];
        if (!std::isfinite(output)) {
            return std::nullopt;
        }
        result[i] = (negative == Negative::kClamp) ? std::max(0.0, output) : output;
    }
    return result;
}

std::optional<UdalsRgb> UDalsStockModel::samplePixels(const uint8_t* rgba, size_t bufWidth,
                                                      size_t bufHeight, size_t stridePixels,
                                                      int32_t bufLeft, int32_t bufTop) const {
    if (!mLoaded || rgba == nullptr || mGrid <= 0 || mBlockSize <= 0 ||
        mGeometry.gridLeft < bufLeft || mGeometry.gridTop < bufTop || stridePixels < bufWidth) {
        return std::nullopt;
    }
    const size_t offsetX = static_cast<size_t>(static_cast<int64_t>(mGeometry.gridLeft) -
                                               static_cast<int64_t>(bufLeft));
    const size_t offsetY = static_cast<size_t>(static_cast<int64_t>(mGeometry.gridTop) -
                                               static_cast<int64_t>(bufTop));
    const size_t grid = static_cast<size_t>(mGrid);
    const size_t blockSize = static_cast<size_t>(mBlockSize);
    const size_t gridPixels = grid * blockSize;
    if (bufWidth < gridPixels || offsetX > bufWidth - gridPixels || bufHeight < gridPixels ||
        offsetY > bufHeight - gridPixels) {
        return std::nullopt;
    }
    UdalsRgb sum{};
    // Visit blocks in row order, then pixels in column order to preserve exact accumulation order.
    for (size_t by = 0; by < grid; ++by) {
        for (size_t bx = 0; bx < grid; ++bx) {
            const size_t block = by * grid + bx;
            if (mSpatial[0][block] == 0.0 && mSpatial[1][block] == 0.0 &&
                mSpatial[2][block] == 0.0) {
                continue;
            }
            for (size_t x = 0; x < blockSize; ++x) {
                for (size_t y = 0; y < blockSize; ++y) {
                    const size_t py = offsetY + by * blockSize + y;
                    const size_t px = offsetX + bx * blockSize + x;
                    const uint8_t* pixel = rgba + 4 * (py * stridePixels + px);
                    for (size_t c = 0; c < 3; ++c) {
                        sum[c] += mGamma[pixel[c]] * mSpatial[c][block];
                    }
                }
            }
        }
    }
    return sum;
}

double UDalsStockModel::interpolateChannel(const Curve& curve, int dbv, size_t channel) {
    if (dbv <= curve.front().dbv) {
        return curve.front().channels[channel];
    }
    if (dbv >= curve.back().dbv) {
        return curve.back().channels[channel];
    }
    auto upper = std::upper_bound(curve.begin(), curve.end(), dbv,
                                  [](int value, const Point& point) { return value < point.dbv; });
    const auto& lower = *(upper - 1);
    const double frac =
            static_cast<double>(dbv - lower.dbv) / static_cast<double>(upper->dbv - lower.dbv);
    return lower.channels[channel] + (upper->channels[channel] - lower.channels[channel]) * frac;
}

std::array<int, 4> UDalsStockModel::computeCalMinDbv(const Curve& original,
                                                     const Curve& calibrated) {
    std::array<int, 4> minDbvs{};
    if (original.empty() || calibrated.empty()) {
        return minDbvs;
    }
    const int overlapMin = std::max(original.front().dbv, calibrated.front().dbv);
    const int overlapMax = std::min(original.back().dbv, calibrated.back().dbv);
    minDbvs.fill(overlapMin);
    if (overlapMin > overlapMax) {
        return minDbvs;
    }
    for (size_t i = 0; i < 4; ++i) {
        double refPeak = 0.0;
        for (const auto& pt : original) {
            refPeak = std::max(refPeak, pt.channels[i]);
        }
        const double minReliableRef = refPeak * kMinCalibrationRefFraction;
        for (const auto& pt : original) {
            if (pt.dbv >= overlapMin && pt.dbv <= overlapMax && pt.channels[i] >= minReliableRef) {
                minDbvs[i] = pt.dbv;
                break;
            }
        }
    }
    return minDbvs;
}

std::optional<UdalsChannels> UDalsStockModel::predictBleed(int dbv, const UdalsRgb& rgb) const {
    if (!mLoaded) {
        return std::nullopt;
    }
    for (double v : rgb) {
        if (!std::isfinite(v) || v < 0.0) {
            return std::nullopt;
        }
    }
    UdalsChannels result{};
    if (dbv <= 0) {
        return result;
    }
    const int modelDbv = std::min(dbv, mNormalMaxDbv);
    UdalsChannels input{static_cast<double>(modelDbv), rgb[0], rgb[1], rgb[2]};
    if (mInputTransform == InputTransform::kAffine) {
        for (size_t i = 0; i < 4; ++i) {
            input[i] = (input[i] - mOffset[i]) / mDivisor[i];
        }
    } else {
        // Matches stock log-input transform (maps [0, 1] via +2 to keep log positive).
        for (double& value : input) {
            value = std::log(value <= 1.0 ? value + 2.0 : value);
        }
    }

    if (mRouting == Routing::kPerChannel) {
        for (size_t i = 0; i < 4; ++i) {
            const auto predicted = mNetworks[i].evaluate(input);
            if (!predicted) {
                return std::nullopt;
            }
            result[i] = (*predicted)[0];
        }
    } else {
        const Network* selected = &mNetworks.back();
        for (const auto& net : mNetworks) {
            if (!net.maxDbv || modelDbv <= *net.maxDbv) {
                selected = &net;
                break;
            }
        }
        const auto predicted = selected->evaluate(input);
        if (!predicted) {
            return std::nullopt;
        }
        result = *predicted;
    }

    // Apply per-unit calibration smoothly across DBV, skipping coarsely quantized low-DBV
    // reference rows (<2% of peak counts) and bounding ratios to [0.5, 2.0].
    if (!mCalibrated.empty() && !mOriginal.empty()) {
        const int overlapMin = std::max(mOriginal.front().dbv, mCalibrated.front().dbv);
        const int maxDbv = std::min(mOriginal.back().dbv, mCalibrated.back().dbv);
        if (overlapMin <= maxDbv) {
            for (size_t i = 0; i < 4; ++i) {
                const int calDbv = std::clamp(modelDbv, mCalMinDbv[i], maxDbv);
                const double reference = interpolateChannel(mOriginal, calDbv, i);
                const double measured = interpolateChannel(mCalibrated, calDbv, i);
                if (reference > 0.0) {
                    const double ratio = std::clamp(measured / reference, kMinCalibrationRatio,
                                                    kMaxCalibrationRatio);
                    result[i] *= ratio;
                }
            }
        }
    }

    // Extrapolate HBM (dbv > mNormalMaxDbv) linearly from the peak normal-range stock prediction.
    if (dbv > mNormalMaxDbv) {
        const double hbmScale = std::min(
                static_cast<double>(dbv) / static_cast<double>(mNormalMaxDbv), kMaxHbmScale);
        for (double& ch : result) {
            ch *= hbmScale;
        }
    }
    for (double ch : result) {
        if (!std::isfinite(ch)) {
            return std::nullopt;
        }
    }
    return result;
}

float UDalsStockModel::computeLux(const UdalsChannels& raw, const UdalsChannels& bleed,
                                  int dbv) const {
    if (!mLoaded) {
        return 0.0f;
    }
    UdalsChannels corrected{};
    for (size_t i = 0; i < 4; ++i) {
        corrected[i] = std::max(0.0, raw[i] - bleed[i]) * mScale[i];
    }
    // Stock tcs3701 checks saturation on C/R/G (raw[0..2]), excluding blue.
    if (mLux.saturationRaw > 0.0 && (raw[0] > mLux.saturationRaw || raw[1] > mLux.saturationRaw ||
                                     raw[2] > mLux.saturationRaw)) {
        return static_cast<float>(mLux.saturationLux);
    }
    // Round each accumulated channel term to float to match stock evaluation.
    float value = 0.0f;
    for (size_t i = 0; i < 4; ++i) {
        value = static_cast<float>(static_cast<double>(value) +
                                   corrected[i] * mCoefficients[i + 1]);
    }
    if (mLux.coefScale) {
        value = static_cast<float>(static_cast<double>(value) * mCoefficients[0]);
    }
    if (mLux.divisor != 1.0) {
        value = static_cast<float>(static_cast<double>(value) / mLux.divisor);
    }
    if (mLux.dbvOffsetAbove > 0 && dbv > mLux.dbvOffsetAbove) {
        value += static_cast<float>(mLux.dbvOffset);
    }
    if (mLux.lowLuxThreshold > 0.0 && value < static_cast<float>(mLux.lowLuxThreshold)) {
        value += static_cast<float>(mLux.lowLuxOffset);
    }
    return std::max(0.0f, value);
}
