/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "UDalsStockModel.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {

std::string makeConfigJson(const std::string& dataW, const std::string& dataWDc = "") {
    std::string json = R"({
        "Als": {
            "cwbInfo": {
                "Center": "15,25",
                "Radius": "1,2,4"
            },
            "channel_coef": {
                "owner": "test_als",
                "coef_data": "2.0,1.0,2.0,3.0,4.0"
            },
            "panel_Info_cali_ori": {
                "owner": "test_als",
                "data_w": )" +
                       dataW + R"(
            })";
    if (!dataWDc.empty()) {
        json += R"(,
            "panel_Info_cali_ori_dc": {
                "owner": "test_als",
                "data_w": )" +
                dataWDc + R"(
            })";
    }
    json += R"(
        }
    })";
    return json;
}

std::string makePerChannelModelJson(const std::string& extraFields = "") {
    // 3x3 grid, block_size=3 -> 9x9 grid, radius 4 -> 4*2+1=9.
    // Layer 0: 4 -> 3 asymmetric matrix so any transpose changes outputs
    // drastically. Layer 1: 3 -> 1.
    return R"({
        "version": 1,
        "sensor_owner": "test_als",
        "grid": 3,
        "block_size": 3,
        "gamma": 2.2,
        "msg_unknown1": 3,
        "spatial": [
            [1, 2, 3, 4, 5, 6, 7, 8, 9],
            [2, 1, 2, 1, 2, 1, 2, 1, 2],
            [0.5, 0.5, 0.5, 1.0, 1.0, 1.0, 1.5, 1.5, 1.5]
        ],
        "input_transform": "affine",
        "input_offset": [10.0, 0.0, 0.0, 0.0],
        "input_divisor": [1000.0, 100.0, 200.0, 400.0],
        "routing": "per_channel",)" +
           extraFields + R"(
        "networks": [
            {
                "exponent": [3.0],
                "divisor": [2.0],
                "negative": "allow",
                "layers": [
                    {
                        "inputs": 4,
                        "outputs": 3,
                        "weights": [
                            1.0, -2.0, 0.5,
                            0.25, 3.0, -1.0,
                            -0.5, 1.5, 2.0,
                            2.0, -0.5, 1.0
                        ],
                        "bias": [0.1, -0.2, 0.3]
                    },
                    {
                        "inputs": 3,
                        "outputs": 1,
                        "weights": [10.0, -5.0, 20.0],
                        "bias": [1.5]
                    }
                ]
            },
            {
                "exponent": [2.5],
                "divisor": [1.0],
                "negative": "clamp",
                "layers": [
                    {
                        "inputs": 4,
                        "outputs": 1,
                        "weights": [0.0, 0.0, 0.0, 0.0],
                        "bias": [300.0]
                    }
                ]
            },
            {
                "exponent": [2.0],
                "divisor": [1.0],
                "negative": "zero",
                "layers": [
                    {
                        "inputs": 4,
                        "outputs": 1,
                        "weights": [0.0, 0.0, 0.0, 0.0],
                        "bias": [-10.0]
                    }
                ]
            },
            {
                "exponent": [2.0],
                "divisor": [1.0],
                "negative": "allow",
                "layers": [
                    {
                        "inputs": 4,
                        "outputs": 1,
                        "weights": [10.0, 0.0, 0.0, 0.0],
                        "bias": [0.0]
                    }
                ]
            }
        ],
        "lux": {
            "coef_scale": true,
            "divisor": 10.0,
            "saturation_raw": 50000.0,
            "saturation_lux": 100000.0,
            "dbv_offset_above": 1000,
            "dbv_offset": 5.0,
            "low_lux_threshold": 20.0,
            "low_lux_offset": -1.5
        }
    })";
}

TEST(UDalsStockModelTest, AsymmetricMatrixLayoutAndOutputFormula) {
    UDalsStockModel model;
    std::string error;
    const std::string config = makeConfigJson(R"([
        "0,0,0,0,0",
        "1010,100,100,100,100"
    ])");
    ASSERT_TRUE(model.loadFromStrings(makePerChannelModelJson(), config, std::nullopt, &error))
            << error;
    EXPECT_EQ(model.sensorOwner(), "test_als");
    EXPECT_FLOAT_EQ(model.defaultMsgUnknown1(), 3.0f);
    EXPECT_EQ(model.normalMaxDbv(), 1010);

    // Input: dbv=510 -> x0=(510-10)/1000=0.5, rgb=(50, 100, 200) -> x=(0.5, 0.5,
    // 0.5, 0.5).
    const UdalsChannels bleed = model.predictBleed(510, /*dc=*/false, {50.0, 100.0, 200.0});

    // Hand-compute channel 0 using weights[i * outputs + j]:
    // h0 = 0.5*(1.0 + 0.25 - 0.5 + 2.0) + 0.1 = 1.475 -> ReLU 1.475
    // h1 = 0.5*(-2.0 + 3.0 + 1.5 - 0.5) - 0.2 = 0.800 -> ReLU 0.800
    // h2 = 0.5*(0.5 - 1.0 + 2.0 + 1.0) + 0.3 = 1.550 -> ReLU 1.550
    // out0 = 1.475*10 - 0.8*5 + 1.55*20 + 1.5 = 43.25
    // ch0 = (10^(3.0 - 43.25/100.0) - 1) / 2.0
    const double expectedCh0 = (std::pow(10.0, 3.0 - 43.25 / 100.0) - 1.0) / 2.0;
    EXPECT_NEAR(bleed[0], expectedCh0, 1e-9);

    // Channel 1: bias=300 -> 10^(2.5 - 3.0) - 1 < 0 -> negative="clamp" clamps to
    // 0.
    EXPECT_DOUBLE_EQ(bleed[1], 0.0);

    // Channel 2: raw output=-10 < 0 -> negative="zero" forces 0 even though 10^(2
    // - (-0.1)) > 1.
    EXPECT_DOUBLE_EQ(bleed[2], 0.0);

    // Channel 3: out = 0.5 * 10 = 5.0 -> 10^(2.0 - 0.05) - 1.
    const double expectedCh3 = std::pow(10.0, 2.0 - 0.05) - 1.0;
    EXPECT_NEAR(bleed[3], expectedCh3, 1e-9);
}

TEST(UDalsStockModelTest, LogTransformAndDbvDcRouting) {
    const std::string modelJson = R"({
        "version": 1,
        "sensor_owner": "test_als",
        "grid": 3,
        "block_size": 3,
        "gamma": 2.0,
        "spatial": [
            [1,1,1,1,1,1,1,1,1],
            [1,1,1,1,1,1,1,1,1],
            [1,1,1,1,1,1,1,1,1]
        ],
        "input_transform": "log",
        "routing": "dbv_rules",
        "dc_curve_max_dbv": 400,
        "networks": [
            {
                "max_dbv": 400,
                "dc": false,
                "exponent": [2.0, 2.0, 2.0, 2.0],
                "divisor": [1.0, 1.0, 1.0, 1.0],
                "negative": "allow",
                "layers": [
                    {
                        "inputs": 4,
                        "outputs": 4,
                        "weights": [
                            10.0, 0.0, 0.0, 0.0,
                            0.0, 10.0, 0.0, 0.0,
                            0.0, 0.0, 10.0, 0.0,
                            0.0, 0.0, 0.0, 10.0
                        ],
                        "bias": [0.0, 0.0, 0.0, 0.0]
                    }
                ]
            },
            {
                "max_dbv": 400,
                "dc": true,
                "exponent": [3.0, 3.0, 3.0, 3.0],
                "divisor": [1.0, 1.0, 1.0, 1.0],
                "negative": "allow",
                "layers": [
                    {
                        "inputs": 4,
                        "outputs": 4,
                        "weights": [
                            0.0, 0.0, 0.0, 0.0,
                            0.0, 0.0, 0.0, 0.0,
                            0.0, 0.0, 0.0, 0.0,
                            0.0, 0.0, 0.0, 0.0
                        ],
                        "bias": [100.0, 100.0, 100.0, 100.0]
                    }
                ]
            },
            {
                "exponent": [4.0, 4.0, 4.0, 4.0],
                "divisor": [1.0, 1.0, 1.0, 1.0],
                "negative": "allow",
                "layers": [
                    {
                        "inputs": 4,
                        "outputs": 4,
                        "weights": [
                            0.0, 0.0, 0.0, 0.0,
                            0.0, 0.0, 0.0, 0.0,
                            0.0, 0.0, 0.0, 0.0,
                            0.0, 0.0, 0.0, 0.0
                        ],
                        "bias": [100.0, 100.0, 100.0, 100.0]
                    }
                ]
            }
        ]
    })";
    const std::string config = makeConfigJson(R"([
        "0,0,0,0,0",
        "1000,100,100,100,100"
    ])");

    UDalsStockModel model;
    std::string error;
    ASSERT_TRUE(model.loadFromStrings(modelJson, config, std::nullopt, &error)) << error;

    // Low DBV, dc=false: log(v <= 1 ? v + 2 : v).
    const UdalsChannels lowNormal = model.predictBleed(100, /*dc=*/false, {0.0, 1.0, 10.0});
    EXPECT_NEAR(lowNormal[0], std::pow(10.0, 2.0 - 10.0 * std::log(100.0) / 100.0) - 1.0, 1e-9);
    EXPECT_NEAR(lowNormal[1], std::pow(10.0, 2.0 - 10.0 * std::log(2.0) / 100.0) - 1.0, 1e-9);
    EXPECT_NEAR(lowNormal[2], std::pow(10.0, 2.0 - 10.0 * std::log(3.0) / 100.0) - 1.0, 1e-9);
    EXPECT_NEAR(lowNormal[3], std::pow(10.0, 2.0 - 10.0 * std::log(10.0) / 100.0) - 1.0, 1e-9);

    // Low DBV, dc=true: selects second network -> 10^(3 - 1) - 1 = 99.
    const UdalsChannels lowDc = model.predictBleed(100, /*dc=*/true, {0.0, 0.0, 0.0});
    EXPECT_NEAR(lowDc[0], 99.0, 1e-9);

    // High DBV: selects catch-all network -> 10^(4 - 1) - 1 = 999.
    const UdalsChannels high = model.predictBleed(500, /*dc=*/false, {0.0, 0.0, 0.0});
    EXPECT_NEAR(high[0], 999.0, 1e-9);
}

TEST(UDalsStockModelTest, SpatialSamplingAndRoiAlignment) {
    UDalsStockModel model;
    std::string error;
    const std::string config = makeConfigJson(R"([
        "0,0,0,0,0",
        "1000,100,100,100,100"
    ])");
    ASSERT_TRUE(model.loadFromStrings(makePerChannelModelJson(), config, std::nullopt, &error))
            << error;

    // Center=(15, 25), radius[2]=4 -> grid=[11, 21, 9x9], aligned ROI=[10, 20,
    // 26, 36].
    const UdalsGeometry geo = model.geometry();
    EXPECT_EQ(geo.gridLeft, 11);
    EXPECT_EQ(geo.gridTop, 21);
    EXPECT_EQ(geo.gridWidth, 9);
    EXPECT_EQ(geo.gridHeight, 9);
    EXPECT_EQ(geo.roiLeft, 10);
    EXPECT_EQ(geo.roiTop, 20);
    EXPECT_EQ(geo.roiRight, 26);
    EXPECT_EQ(geo.roiBottom, 36);

    const size_t stride = 16;
    std::vector<uint8_t> buf(stride * 16 * 4, 0);
    for (size_t i = 0; i < stride * 16; ++i) {
        buf[4 * i + 0] = 255;
        buf[4 * i + 1] = 255;
        buf[4 * i + 2] = 255;
        buf[4 * i + 3] = 255;
    }
    const UdalsRgb white = model.samplePixels(buf.data(), stride, geo.roiLeft, geo.roiTop);
    const UdalsRgb expectedWhite = model.maxWhiteRgb();
    for (size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(white[c], expectedWhite[c], 1e-6);
    }

    // Light only block (bx=2, by=1) -> block index 5 (spatial weights: R=6, G=1,
    // B=1.0).
    std::fill(buf.begin(), buf.end(), 0);
    const size_t offX = static_cast<size_t>(geo.gridLeft - geo.roiLeft);
    const size_t offY = static_cast<size_t>(geo.gridTop - geo.roiTop);
    const size_t px = offX + 2 * 3 + 1;
    const size_t py = offY + 1 * 3 + 2;
    buf[4 * (py * stride + px) + 0] = 100;
    buf[4 * (py * stride + px) + 1] = 150;
    buf[4 * (py * stride + px) + 2] = 200;

    const UdalsRgb single = model.samplePixels(buf.data(), stride, geo.roiLeft, geo.roiTop);
    EXPECT_NEAR(single[0], std::pow(100.0, 2.2) * 6.0, 1e-6);
    EXPECT_NEAR(single[1], std::pow(150.0, 2.2) * 1.0, 1e-6);
    EXPECT_NEAR(single[2], std::pow(200.0, 2.2) * 1.0, 1e-6);
}

TEST(UDalsStockModelTest, NormalMaxDbvAndHbmExtrapolation) {
    const std::string config = makeConfigJson(R"([
        "0,0,0,0,0",
        "2000,100,100,100,100"
    ])");

    // Explicit normal_max_dbv=1000 overrides table max 2000.
    UDalsStockModel model;
    std::string error;
    ASSERT_TRUE(model.loadFromStrings(makePerChannelModelJson(R"("normal_max_dbv": 1000,)"), config,
                                      std::nullopt, &error))
            << error;
    EXPECT_EQ(model.normalMaxDbv(), 1000);

    const UdalsRgb rgb{50.0, 100.0, 200.0};
    const UdalsChannels peak = model.predictBleed(1000, /*dc=*/false, rgb);
    const UdalsChannels hbm15x = model.predictBleed(1500, /*dc=*/false, rgb);
    const UdalsChannels hbmCap = model.predictBleed(5000, /*dc=*/false, rgb);
    EXPECT_NEAR(hbm15x[0], peak[0] * 1.5, 1e-9);
    EXPECT_NEAR(hbmCap[0], peak[0] * 3.0, 1e-9);

    // Invalid normal_max_dbv (> table max or <= 0) must be rejected without
    // clobbering model.
    EXPECT_FALSE(model.loadFromStrings(makePerChannelModelJson(R"("normal_max_dbv": 2001,)"),
                                       config, std::nullopt, &error));
    EXPECT_FALSE(model.loadFromStrings(makePerChannelModelJson(R"("normal_max_dbv": 0,)"), config,
                                       std::nullopt, &error));
    EXPECT_TRUE(model.isLoaded());
    EXPECT_EQ(model.normalMaxDbv(), 1000);
}

TEST(UDalsStockModelTest, PersistCalibrationContinuityClampingAndWarnings) {
    // Reference table starts above zero (dbv=50) to verify low-end continuity.
    const std::string config = makeConfigJson(R"([
        "50,10,10,10,10",
        "500,100,100,100,100",
        "1000,200,200,200,200"
    ])");

    UDalsStockModel baseline;
    std::string error;
    ASSERT_TRUE(baseline.loadFromStrings(makePerChannelModelJson(), config, std::nullopt, &error))
            << error;
    const UdalsRgb rgb{50.0, 100.0, 200.0};
    const UdalsChannels baseLow = baseline.predictBleed(20, /*dc=*/false, rgb);
    const UdalsChannels baseMid = baseline.predictBleed(500, /*dc=*/false, rgb);

    // Persist curve has 2 rows (size mismatch warning), extreme low/high channel
    // ratios (including a quantized zero channel), and trailing comma +
    // whitespace in channel_scale.
    const std::string calJson = R"({
        "Als": {
            "panel_Info_cali": {
                "data_w": [
                    "50,15,10,10,0",
                    "1000,1000,200,200,20"
                ]
            },
            "channel_scale": {
                "scale_data": "1.2, 1.0, 1.0, 1.0,   "
            }
        }
    })";

    UDalsStockModel calibrated;
    std::string warning;
    ASSERT_TRUE(calibrated.loadFromStrings(makePerChannelModelJson(), config, calJson, &error,
                                           &warning))
            << error;
    EXPECT_FALSE(warning.empty());

    // Below table start (dbv=20 < 50): smoothly applies dbv=50 ratios (ch0=1.5,
    // ch3=0->clamped 0.5).
    const UdalsChannels calLow = calibrated.predictBleed(20, /*dc=*/false, rgb);
    EXPECT_NEAR(calLow[0], baseLow[0] * 1.5, 1e-9);
    EXPECT_NEAR(calLow[3], baseLow[3] * 0.5, 1e-9);

    // Mid DBV (500): ref=(100,100,100,100), cal interpolated between (50,15..0)
    // and (1000,1000..20)
    // -> ch0 ratio > 2.0 clamped to 2.0, ch3 ratio < 0.5 clamped to 0.5.
    const UdalsChannels calMid = calibrated.predictBleed(500, /*dc=*/false, rgb);
    EXPECT_NEAR(calMid[0], baseMid[0] * 2.0, 1e-9);
    EXPECT_NEAR(calMid[3], baseMid[3] * 0.5, 1e-9);

    // Verify channel_scale="1.2, 1.0, 1.0, 1.0,   " applied to clear channel in
    // computeLux. raw=[100, 0, 0, 0], bleed=[0,0,0,0]: baseline = 100*1*2/10
    // = 20.0; scaled = 120*1*2/10 = 24.0.
    EXPECT_NEAR(baseline.computeLux({100.0, 0.0, 0.0, 0.0}, {}, 500), 20.0f, 1e-5f);
    EXPECT_NEAR(calibrated.computeLux({100.0, 0.0, 0.0, 0.0}, {}, 500), 24.0f, 1e-5f);

    // Non-overlapping persist curve warns and skips curve scaling without failing
    // load.
    const std::string disjointCal = R"({
        "Als": {
            "panel_Info_cali": {
                "data_w": [
                    "1500,100,100,100,100",
                    "2000,200,200,200,200"
                ]
            }
        }
    })";
    UDalsStockModel disjoint;
    warning.clear();
    ASSERT_TRUE(disjoint.loadFromStrings(makePerChannelModelJson(), config, disjointCal, &error,
                                         &warning))
            << error;
    EXPECT_FALSE(warning.empty());
    EXPECT_NEAR(disjoint.predictBleed(500, /*dc=*/false, rgb)[0], baseMid[0], 1e-9);

    // Malformed persist JSON warns and falls back to unity.
    UDalsStockModel malformed;
    warning.clear();
    ASSERT_TRUE(malformed.loadFromStrings(makePerChannelModelJson(), config, "{bad json", &error,
                                          &warning))
            << error;
    EXPECT_FALSE(warning.empty());
    EXPECT_NEAR(malformed.predictBleed(500, /*dc=*/false, rgb)[0], baseMid[0], 1e-9);

    // Uncalibrated persist tables (ver_w="0", channel_scale.ver="0") are skipped cleanly.
    const std::string uncalibratedCal = R"({
        "Als": {
            "panel_Info_cali": {
                "owner": "test_als",
                "ver_w": "0",
                "data_w": [
                    "50,100,100,100,100",
                    "1000,2000,2000,2000,2000"
                ]
            },
            "channel_scale": {
                "owner": "test_als",
                "ver": "0",
                "scale_data": "1.5,1.5,1.5,1.5,"
            }
        }
    })";
    UDalsStockModel uncalibrated;
    warning.clear();
    ASSERT_TRUE(uncalibrated.loadFromStrings(makePerChannelModelJson(), config, uncalibratedCal,
                                             &error, &warning))
            << error;
    EXPECT_TRUE(warning.empty());
    EXPECT_NEAR(uncalibrated.predictBleed(500, /*dc=*/false, rgb)[0], baseMid[0], 1e-9);
    EXPECT_NEAR(uncalibrated.computeLux({100.0, 0.0, 0.0, 0.0}, {}, 500), 20.0f, 1e-5f);

    // Coarsely quantized low-DBV reference rows (<2% of peak counts) are skipped in favor of
    // the first reliable DBV row so dark-room bleed does not dip due to integer quantization.
    const std::string lowQuantConfig = makeConfigJson(R"([
        "0,0,0,0,0",
        "10,2,2,2,2",
        "50,10,10,10,10",
        "1000,200,200,200,200"
    ])");
    const std::string lowQuantCal = R"({
        "Als": {
            "panel_Info_cali": {
                "owner": "test_als",
                "ver_w": "1",
                "data_w": [
                    "0,0,0,0,0",
                    "10,1,1,1,1",
                    "50,15,15,15,15",
                    "1000,200,200,200,200"
                ]
            }
        }
    })";
    UDalsStockModel lowQuantBase;
    UDalsStockModel lowQuantModel;
    ASSERT_TRUE(lowQuantBase.loadFromStrings(makePerChannelModelJson(), lowQuantConfig,
                                             std::nullopt, &error))
            << error;
    warning.clear();
    ASSERT_TRUE(lowQuantModel.loadFromStrings(makePerChannelModelJson(), lowQuantConfig,
                                              lowQuantCal, &error, &warning))
            << error;
    EXPECT_TRUE(warning.empty());
    // At dbv=10 (ref=2 < 2% of 200), uses dbv=50 ratio (15/10 = 1.5), not quantized 1/2 = 0.5.
    EXPECT_NEAR(lowQuantModel.predictBleed(10, /*dc=*/false, rgb)[0],
                lowQuantBase.predictBleed(10, /*dc=*/false, rgb)[0] * 1.5, 1e-9);
}

TEST(UDalsStockModelTest, ComputeLuxAndStockLuxFilter) {
    UDalsStockModel model;
    std::string error;
    const std::string config = makeConfigJson(R"([
        "0,0,0,0,0",
        "2000,100,100,100,100"
    ])");
    ASSERT_TRUE(model.loadFromStrings(makePerChannelModelJson(), config, std::nullopt, &error))
            << error;

    // coef_data = [2.0, 1.0, 2.0, 3.0, 4.0], coef_scale=true, divisor=10.
    // raw-bleed = [10, 5, 0, 5] -> dot = 10 + 10 + 0 + 20 = 40 -> *2 /10 = 8.0.
    // dbv=1200 > 1000 -> +5.0 = 13.0; < 20.0 -> -1.5 = 11.5.
    EXPECT_NEAR(model.computeLux({15.0, 10.0, 5.0, 5.0}, {5.0, 5.0, 10.0, 0.0}, 1200), 11.5f,
                1e-5f);

    // Saturation trigger when any of raw[0..2] > 50000.
    EXPECT_FLOAT_EQ(model.computeLux({50001.0, 0.0, 0.0, 0.0}, {}, 500), 100000.0f);

    // StockLuxFilter: median truncation (including > INT_MAX without UB) and
    // tiered deadband.
    StockLuxFilter filter;
    StockLuxFilterConfig fltCfg;
    fltCfg.medianWindow = 3;
    fltCfg.truncateMedianToInt = true;
    fltCfg.deadbandStrictLess = true;
    fltCfg.deadbandTiers = {{50.0, 0.1}, {std::nullopt, 0.05}};
    filter.configure(fltCfg);

    EXPECT_FALSE(filter.apply(std::numeric_limits<float>::quiet_NaN()).has_value());
    EXPECT_FALSE(filter.apply(std::numeric_limits<float>::infinity()).has_value());

    const auto first = filter.apply(100.4f);
    ASSERT_TRUE(first.has_value());
    EXPECT_FLOAT_EQ(*first, 100.4f);
    filter.markReported(*first);

    // Within 5% deadband of 100.4 (< 5.02) -> suppressed.
    EXPECT_FALSE(filter.apply(103.9f).has_value());

    // Third sample completes 3-element median window {100.4, 103.9, 120.7} ->
    // median 103.9 -> truncated to 103.0 -> diff 2.6 < 5.02 -> suppressed.
    EXPECT_FALSE(filter.apply(120.7f).has_value());

    // Large values > INT_MAX exercise std::trunc without signed-int overflow UB.
    filter.reset();
    const float huge = 3.0e9f;
    EXPECT_TRUE(filter.apply(huge).has_value());
    EXPECT_TRUE(filter.apply(huge + 1024.0f).has_value());
    const auto hugeMed = filter.apply(huge + 2048.0f);
    ASSERT_TRUE(hugeMed.has_value());
    EXPECT_FLOAT_EQ(*hugeMed, std::trunc(huge + 1024.0f));

    // Low-lux averaging window smooths stable dim readings and resets on large
    // jumps.
    StockLuxFilter lowFilter;
    StockLuxFilterConfig lowCfg;
    lowCfg.lowLuxWindow = 3;
    lowFilter.configure(lowCfg);
    EXPECT_FLOAT_EQ(*lowFilter.apply(4.0f), 4.0f);
    EXPECT_FLOAT_EQ(*lowFilter.apply(6.0f), 4.0f);
    EXPECT_FLOAT_EQ(*lowFilter.apply(5.0f), 5.0f);
    EXPECT_FLOAT_EQ(*lowFilter.apply(50.0f), 50.0f);
}

}  // namespace
