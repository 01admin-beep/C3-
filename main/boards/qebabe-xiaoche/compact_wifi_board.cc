#include "compact_wifi_board.h"
#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "display/oled_display.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "lamp_controller.h"
#include "led/single_led.h"
#include "assets/lang_config.h"
#include "settings.h"
#include <wifi_manager.h>

// Forward declaration for Application function
extern "C" void HandleMotorActionForApplication(int direction, int speed, int duration_ms, int priority);
extern "C" void HandleMotorActionForEmotion(const char* emotion);



#include <esp_log.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/ledc.h>
#include <soc/soc_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <cstdio>
#include <utility>
#include <string>

#ifdef SH1106
#include <esp_lcd_panel_sh1106.h>
#endif

#define TAG "CompactWifiBoard"

// Global pointer to motor controller for Application callbacks
class CompactWifiBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t display_i2c_bus_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Display* display_ = nullptr;
    Button boot_button_;
    Button touch_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    uint8_t display_addr_ = 0x3C;            // 探测到的 OLED I2C 地址
    bool has_oled_ = false;                  // OLED 初始化成功后置位，防止误强转 NoDisplay

    void InitializeDisplayI2c() {
        // ── 自动探测 OLED 的 I2C 引脚与地址 ──
        //   本板是双轮 MX1508 驱动，电机占用 8/19/20/21，绝不能在探测时乱扫这些脚。
        //   1) NVS 里上次扫到的引脚（秒连）
        //   2) 常见组合（SDA=2/SCL=1 是这台机实测接线）
        //   3) 安全引脚组合扫描，扫到后写入 NVS
        static const uint8_t kAddrs[] = {0x3C, 0x3D};
        Settings display_settings("display");

        auto try_pair = [this](int sda, int scl) -> int {
            if (sda < 0 || scl < 0 || sda == scl) return -1;
            i2c_master_bus_config_t bus_config = {
                .i2c_port = (i2c_port_t)0,
                .sda_io_num = (gpio_num_t)sda,
                .scl_io_num = (gpio_num_t)scl,
                .clk_source = I2C_CLK_SRC_DEFAULT,
                .glitch_ignore_cnt = 7,
                .intr_priority = 0,
                .trans_queue_depth = 0,
                .flags = {
                    .enable_internal_pullup = 1,
                },
            };
            i2c_master_bus_handle_t bus = nullptr;
            if (i2c_new_master_bus(&bus_config, &bus) != ESP_OK) return -1;
            int found = -1;
            for (uint8_t addr : kAddrs) {
                if (i2c_master_probe(bus, addr, 20) == ESP_OK) { found = addr; break; }
            }
            if (found < 0) {
                i2c_del_master_bus(bus);
                return -1;
            }
            display_i2c_bus_ = bus;
            return found;
        };

        auto save_pins = [](int sda, int scl) {
            Settings("display", true).SetInt("i2c_pins", (sda << 8) | scl);
        };

        // 1) NVS 缓存
        int saved = display_settings.GetInt("i2c_pins", -1);
        if (saved > 0) {
            int addr = try_pair(saved >> 8, saved & 0xFF);
            if (addr >= 0) {
                display_addr_ = (uint8_t)addr;
                ESP_LOGI(TAG, "OLED found (NVS): SDA=%d SCL=%d addr=0x%02X", saved >> 8, saved & 0xFF, addr);
                return;
            }
        }

        // 2) 常见组合。禁用电机 12/13/14/21、音频 4-7/15/16、灯 18、按键 39/40/47、USB 19/20。
        static const int kCommon[][2] = {
            {DISPLAY_SDA_PIN, DISPLAY_SCL_PIN},
            {2, 1}, {1, 2}, {41, 42}, {42, 41},
            {9, 10}, {10, 11}, {11, 38}, {17, 38}, {38, 41},
        };
        for (const auto& pins : kCommon) {
            int addr = try_pair(pins[0], pins[1]);
            if (addr >= 0) {
                display_addr_ = (uint8_t)addr;
                save_pins(pins[0], pins[1]);
                ESP_LOGI(TAG, "OLED found: SDA=%d SCL=%d addr=0x%02X", pins[0], pins[1], addr);
                return;
            }
        }

        // 3) 安全引脚组合扫描：只扫不会干扰电机/音频/按键的脚。
        static const int kScanPins[] = {1, 2, 9, 10, 11, 17, 38, 41, 42};
        const int n = sizeof(kScanPins) / sizeof(kScanPins[0]);
        ESP_LOGI(TAG, "Full I2C pin scan started (%d pairs)...", n * (n - 1));
        for (int i = 0; i < n; i++) {
            for (int j = 0; j < n; j++) {
                if (i == j) continue;
                int addr = try_pair(kScanPins[i], kScanPins[j]);
                if (addr >= 0) {
                    display_addr_ = (uint8_t)addr;
                    save_pins(kScanPins[i], kScanPins[j]);
                    ESP_LOGI(TAG, "OLED found (scan): SDA=%d SCL=%d addr=0x%02X", kScanPins[i], kScanPins[j], addr);
                    return;
                }
            }
        }
        ESP_LOGE(TAG, "OLED not found on any GPIO pair, display disabled");
    }

    void InitializeSsd1306Display() {
        if (display_i2c_bus_ == nullptr) {
            ESP_LOGE(TAG, "OLED I2C bus unavailable, display disabled");
            display_ = new NoDisplay();
            return;
        }

        // SSD1306 config
        esp_lcd_panel_io_i2c_config_t io_config = {
            .dev_addr = display_addr_,
            .on_color_trans_done = nullptr,
            .user_ctx = nullptr,
            .control_phase_bytes = 1,
            .dc_bit_offset = 6,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .flags = {
                .dc_low_on_data = 0,
                .disable_control_phase = 0,
            },
            .scl_speed_hz = 400 * 1000,
        };

        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c_v2(display_i2c_bus_, &io_config, &panel_io_));

        ESP_LOGI(TAG, "Install SSD1306 driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = -1;
        panel_config.bits_per_pixel = 1;

        esp_lcd_panel_ssd1306_config_t ssd1306_config = {
            .height = static_cast<uint8_t>(DISPLAY_HEIGHT),
        };
        panel_config.vendor_config = &ssd1306_config;

#ifdef SH1106
        ESP_ERROR_CHECK(esp_lcd_new_panel_sh1106(panel_io_, &panel_config, &panel_));
#else
        ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1306(panel_io_, &panel_config, &panel_));
#endif
        ESP_LOGI(TAG, "SSD1306 driver installed");

        // Reset the display
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        if (esp_lcd_panel_init(panel_) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize display");
            display_ = new NoDisplay();
            return;
        }
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, false));

        // Set the display to on
        ESP_LOGI(TAG, "Turning display on");
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new OledDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        has_oled_ = true;
        // 恢复用户上次选择的待机壁纸（网页 /api/theme 切换后保存在 NVS）
        static_cast<OledDisplay*>(display_)->SetWallpaper(
            Settings("display").GetInt("wallpaper", 0));
    }

    void InitializeButtons() {
        boot_button_.OnClick([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                // Get the current board instance and call EnterWifiConfigMode
                auto board = static_cast<WifiBoard*>(&Board::GetInstance());
                board->EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
        boot_button_.OnLongPress([this]() {
            // 长按 BOOT 循环切换待机壁纸（与网页 /api/theme 一致，切完存 NVS）
            auto* oled = static_cast<OledDisplay*>(GetDisplay());
            if (!has_oled_ || !oled) return;
            int wp = oled->NextWallpaper();
            Settings("display", true).SetInt("wallpaper", wp);
            ESP_LOGI(TAG, "wallpaper -> %d (%s)", wp, OledDisplay::WallpaperName(wp));
        });
        touch_button_.OnPressDown([]() {
            Application::GetInstance().StartListening();
        });
        touch_button_.OnPressUp([]() {
            Application::GetInstance().StopListening();
        });

        volume_up_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        volume_up_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(100);
            GetDisplay()->ShowNotification(Lang::Strings::MAX_VOLUME);
        });

        volume_down_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        volume_down_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(0);
            GetDisplay()->ShowNotification(Lang::Strings::MUTED);
        });
    }

    // 物联网初始化，逐步迁移到 MCP 协议
    void InitializeTools() {
        static LampController lamp(LAMP_GPIO);
        // No longer using MotorController - all motor control goes through Application
        ESP_LOGI(TAG, "Motor controller initialized (6-pin TB6612): AIN %d/%d PWMA %d | BIN %d/%d PWMB %d | STBY %d",
                 MOTOR_LF_GPIO, MOTOR_LB_GPIO, MOTOR_PWMA_GPIO,
                 MOTOR_RF_GPIO, MOTOR_RB_GPIO, MOTOR_PWMB_GPIO, MOTOR_STBY_GPIO);

        // Add motor control tools to MCP server
        auto& mcp_server = McpServer::GetInstance();

        mcp_server.AddTool("self.motor.move_forward",
            "Move the robot forward with specified speed and duration.\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "  `duration_ms`: Movement duration in milliseconds, default 5000\n"
            "Return:\n"
            "  Success message with parameters",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100),
                Property("duration_ms", kPropertyTypeInteger, 5000, 100, 10000)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                int duration = properties["duration_ms"].value<int>();
                MotorMoveForward(duration, speed);
                return std::string("Moved forward at ") + std::to_string(speed) + "% speed for " + std::to_string(duration) + "ms";
            });

        mcp_server.AddTool("self.motor.move_backward",
            "Move the robot backward with specified speed and duration.\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "  `duration_ms`: Movement duration in milliseconds, default 5000\n"
            "Return:\n"
            "  Success message with parameters",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100),
                Property("duration_ms", kPropertyTypeInteger, 5000, 100, 10000)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                int duration = properties["duration_ms"].value<int>();
                MotorMoveBackward(duration, speed);
                return std::string("Moved backward at ") + std::to_string(speed) + "% speed for " + std::to_string(duration) + "ms";
            });

        mcp_server.AddTool("self.motor.spin_around",
            "Spin the robot around in a full circle with specified speed.\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "Return:\n"
            "  Success message",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                MotorSpinAround(speed);
                return std::string("Spin around completed at ") + std::to_string(speed) + "% speed";
            });

        mcp_server.AddTool("self.motor.turn_left",
            "Turn the robot left with specified speed and duration.\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "  `duration_ms`: Turn duration in milliseconds, default 600 (approx 90 degrees)\n"
            "Return:\n"
            "  Success message with parameters",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100),
                Property("duration_ms", kPropertyTypeInteger, 600, 100, 5000)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                int duration = properties["duration_ms"].value<int>();
                MotorTurnLeftDuration(duration, speed);
                return std::string("Turned left at ") + std::to_string(speed) + "% speed for " + std::to_string(duration) + "ms";
            });

        mcp_server.AddTool("self.motor.turn_right",
            "Turn the robot right with specified speed and duration.\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "  `duration_ms`: Turn duration in milliseconds, default 600 (approx 90 degrees)\n"
            "Return:\n"
            "  Success message with parameters",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100),
                Property("duration_ms", kPropertyTypeInteger, 600, 100, 5000)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                int duration = properties["duration_ms"].value<int>();
                MotorTurnRightDuration(duration, speed);
                return std::string("Turned right at ") + std::to_string(speed) + "% speed for " + std::to_string(duration) + "ms";
            });

        mcp_server.AddTool("self.motor.quick_forward",
            "Quick forward movement for 0.5 seconds with specified speed.\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "Return:\n"
            "  Success message",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                MotorQuickForward(speed);
                return std::string("Quick forward movement completed at ") + std::to_string(speed) + "% speed";
            });

        mcp_server.AddTool("self.motor.quick_backward",
            "Quick backward movement for 0.5 seconds with specified speed.\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "Return:\n"
            "  Success message",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                MotorQuickBackward(speed);
                return std::string("Quick backward movement completed at ") + std::to_string(speed) + "% speed";
            });

        mcp_server.AddTool("self.motor.wiggle",
            "Make the robot perform a quick wiggle movement (turn right briefly).\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "Return:\n"
            "  Success message",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                MotorWiggle(speed);
                return std::string("Wiggle movement completed at ") + std::to_string(speed) + "% speed";
            });

        mcp_server.AddTool("self.motor.dance",
            "Make the robot perform a quick dance movement (move forward briefly).\n"
            "Args:\n"
            "  `speed_percent`: Motor speed (0-100), default 100\n"
            "Return:\n"
            "  Success message",
            PropertyList({
                Property("speed_percent", kPropertyTypeInteger, 100, 0, 100)
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed_percent"].value<int>();
                MotorDance(speed);
                return std::string("Dance movement completed at ") + std::to_string(speed) + "% speed";
            });

        mcp_server.AddTool("self.motor.stop",
            "Stop all motor movement immediately",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForApplication(0, 0, 0, 2); // Stop, high priority
                return std::string("Motor stopped");
            });

        // Animation actions
        mcp_server.AddTool("self.motor.wake_up",
            "Play wake up animation - excited movement to greet the user",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("wake");
                return std::string("Wake up animation played");
            });

        mcp_server.AddTool("self.motor.happy",
            "Play happy animation - playful movements to show joy",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("happy");
                return std::string("Happy animation played");
            });

        mcp_server.AddTool("self.motor.sad",
            "Play sad animation - slow backward movements to show sadness",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("sad");
                return std::string("Sad animation played");
            });

        mcp_server.AddTool("self.motor.thinking",
            "Play thinking animation - small left-right movements",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("thinking");
                return std::string("Thinking animation played");
            });

        mcp_server.AddTool("self.motor.listening",
            "Play listening animation - gentle swaying movements",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("listening");
                return std::string("Listening animation played");
            });

        mcp_server.AddTool("self.motor.speaking",
            "Play speaking animation - forward thrusts",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("speaking");
                return std::string("Speaking animation played");
            });

        mcp_server.AddTool("self.motor.excited",
            "Play excited animation - fast movements in multiple directions",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("excited");
                return std::string("Excited animation played");
            });

        mcp_server.AddTool("self.motor.loving",
            "Play loving animation - gentle forward movements",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("loving");
                return std::string("Loving animation played");
            });

        mcp_server.AddTool("self.motor.angry",
            "Play angry animation - strong backward and forward movements",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("angry");
                return std::string("Angry animation played");
            });

        mcp_server.AddTool("self.motor.surprised",
            "Play surprised animation - quick backward then forward movement",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("surprised");
                return std::string("Surprised animation played");
            });

        mcp_server.AddTool("self.motor.confused",
            "Play confused animation - hesitant left-right movements",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                HandleMotorActionForEmotion("confused");
                return std::string("Confused animation played");
            });

        mcp_server.AddTool("self.network.get_ip",
            "获取当前WiFi IP地址信息，用于语音播报或状态查询",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                auto& wifi = WifiManager::GetInstance();
                std::string ip = wifi.GetIpAddress();
                if (ip.empty()) {
                    return std::string("当前未连接到WiFi网络，无法获取IP地址");
                }
                return std::string("当前IP地址是") + ip;
            });
    }

    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    // Unified motor control through Application (single PWM system)
    void MotorMoveForward(int duration_ms = 5000, uint8_t speed_percent = 100) {
        HandleMotorActionForApplication(4, speed_percent, duration_ms, 2); // 4 = forward, high priority
    }

    void MotorMoveBackward(int duration_ms = 5000, uint8_t speed_percent = 100) {
        HandleMotorActionForApplication(2, speed_percent, duration_ms, 2); // 2 = backward, high priority
    }

    void MotorTurnLeft(int duration_ms = 300, uint8_t speed_percent = 100) {
        HandleMotorActionForApplication(3, speed_percent, duration_ms, 2); // 3 = left, high priority
    }

    void MotorTurnRight(int duration_ms = 300, uint8_t speed_percent = 100) {
        HandleMotorActionForApplication(1, speed_percent, duration_ms, 2); // 1 = right, high priority
    }

    // Alias for compatibility
    void MotorTurnLeftDuration(int duration_ms = 600, uint8_t speed_percent = 100) {
        MotorTurnLeft(duration_ms, speed_percent);
    }

    void MotorTurnRightDuration(int duration_ms = 600, uint8_t speed_percent = 100) {
        MotorTurnRight(duration_ms, speed_percent);
    }

    void MotorStop() {
        HandleMotorActionForApplication(0, 0, 0, 2); // 0 = stop, high priority
    }

    void MotorSpinAround(uint8_t speed_percent = 100) {
        HandleMotorActionForApplication(3, speed_percent, 2000, 2); // Spin = turn left longer, high priority
    }

    void MotorQuickForward(uint8_t speed_percent = 100) {
        HandleMotorActionForApplication(4, speed_percent, 500, 2); // Quick forward, high priority
    }

    void MotorQuickBackward(uint8_t speed_percent = 100) {
        HandleMotorActionForApplication(2, speed_percent, 500, 2); // Quick backward, high priority
    }

    void MotorWiggle(uint8_t speed_percent = 100) {
        // Simple wiggle - just a quick left-right movement for MCP calls
        // Since MCP calls are synchronous, we can't use delays
        HandleMotorActionForApplication(1, speed_percent, 300, 2); // right turn, high priority
    }

public:
    void MotorDance(uint8_t speed_percent = 100) {
        ESP_LOGI(TAG, "电机跳舞: 执行完整的舞蹈序列 (速度: %d%%)", speed_percent);

        // 舞蹈序列：前进 -> 左转 -> 右转 -> 后退 -> 前进 -> 左转 -> 右转 -> 结束
        // 使用高优先级确保舞蹈动作不被其他动作打断

        // 第一步：快速前进
        HandleMotorActionForApplication(4, speed_percent, 300, 2); // forward
        vTaskDelay(pdMS_TO_TICKS(350));

        // 第二步：左转
        HandleMotorActionForApplication(3, speed_percent, 250, 2); // left
        vTaskDelay(pdMS_TO_TICKS(300));

        // 第三步：右转
        HandleMotorActionForApplication(1, speed_percent, 250, 2); // right
        vTaskDelay(pdMS_TO_TICKS(300));

        // 第四步：后退
        HandleMotorActionForApplication(2, speed_percent, 300, 2); // backward
        vTaskDelay(pdMS_TO_TICKS(350));

        // 第五步：前进
        HandleMotorActionForApplication(4, speed_percent, 200, 2); // forward
        vTaskDelay(pdMS_TO_TICKS(250));

        // 第六步：左转
        HandleMotorActionForApplication(3, speed_percent, 200, 2); // left
        vTaskDelay(pdMS_TO_TICKS(250));

        // 第七步：右转
        HandleMotorActionForApplication(1, speed_percent, 200, 2); // right
        vTaskDelay(pdMS_TO_TICKS(250));

        // 第八步：最终前进结束舞蹈
        HandleMotorActionForApplication(4, speed_percent, 400, 2); // forward
    }

public:
    CompactWifiBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        touch_button_(TOUCH_BUTTON_GPIO),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        InitializeDisplayI2c();
        InitializeSsd1306Display();
        InitializeButtons();
        InitializeTools();
    }
    virtual AudioCodec* GetAudioCodec() override {
#ifdef AUDIO_I2S_METHOD_SIMPLEX
        static NoAudioCodecSimplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
#else
        static NoAudioCodecDuplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
#endif
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    // 供文件底部 extern "C" 接口判断 OLED 是否初始化成功
    bool OledReady() const { return has_oled_; }

    // Motor control interface for different emotions and actions
    void OnWakeUp() {
        ESP_LOGI(TAG, "电机情感: 唤醒被触发 - 执行兴奋动作");
        PerformMotorAction(1, 300); // FORWARD for 300ms - 兴奋的前进动作
    }

    void OnHappy() {
        ESP_LOGI(TAG, "电机情感: 开心被触发 - 执行欢快动作");
        PerformMotorAction(1, 200); // FORWARD for 200ms - 简单的开心动作
        vTaskDelay(pdMS_TO_TICKS(100));
        PerformMotorAction(3, 200); // LEFT for 200ms - 左转表示开心
    }

    void OnSad() {
        ESP_LOGI(TAG, "电机情感: 悲伤被触发 - 执行缓慢动作");
        PerformMotorAction(2, 400); // BACKWARD for 400ms - 缓慢后退表示悲伤
    }

    void OnThinking() {
        ESP_LOGI(TAG, "电机情感: 思考被触发 - 执行轻微动作");
        PerformMotorAction(3, 150); // LEFT for 150ms - 轻微左转表示思考
        vTaskDelay(pdMS_TO_TICKS(200));
        PerformMotorAction(4, 150); // RIGHT for 150ms - 右转表示思考
    }

    void OnListening() {
        ESP_LOGI(TAG, "电机情感: 倾听被触发 - 执行轻柔动作");
        PerformMotorAction(3, 100); // LEFT for 100ms - 轻柔左转
        vTaskDelay(pdMS_TO_TICKS(150));
        PerformMotorAction(4, 100); // RIGHT for 100ms - 右转表示倾听
    }

    void OnSpeaking() {
        ESP_LOGI(TAG, "电机情感: 说话被触发 - 执行前进动作");
        PerformMotorAction(1, 250); // FORWARD for 250ms - 前进表示说话
    }

    void OnExcited() {
        ESP_LOGI(TAG, "电机情感: 兴奋被触发 - 执行快速动作");
        PerformMotorAction(1, 150); // FORWARD for 150ms - 快速前进
        vTaskDelay(pdMS_TO_TICKS(50));
        PerformMotorAction(3, 150); // LEFT for 150ms - 快速左转
        vTaskDelay(pdMS_TO_TICKS(50));
        PerformMotorAction(4, 150); // RIGHT for 150ms - 快速右转
    }

    void OnLoving() {
        ESP_LOGI(TAG, "电机情感: 爱慕被触发 - 执行温柔动作");
        PerformMotorAction(1, 300); // FORWARD for 300ms - 温柔前进
        vTaskDelay(pdMS_TO_TICKS(200));
        PerformMotorAction(3, 200); // LEFT for 200ms - 轻柔左转
    }

    void OnAngry() {
        ESP_LOGI(TAG, "电机情感: 生气被触发 - 执行强烈动作");
        PerformMotorAction(2, 200); // BACKWARD for 200ms - 后退表示生气
        vTaskDelay(pdMS_TO_TICKS(100));
        PerformMotorAction(1, 200); // FORWARD for 200ms - 前冲表示生气
    }

    void OnSurprised() {
        ESP_LOGI(TAG, "电机情感: 惊讶被触发 - 执行突然动作");
        PerformMotorAction(2, 100); // BACKWARD for 100ms - 快速后退
        vTaskDelay(pdMS_TO_TICKS(150));
        PerformMotorAction(1, 200); // FORWARD for 200ms - 前进表示惊讶
    }

    void OnConfused() {
        ESP_LOGI(TAG, "电机情感: 困惑被触发 - 执行犹豫动作");
        PerformMotorAction(3, 100); // LEFT for 100ms - 犹豫左转
        vTaskDelay(pdMS_TO_TICKS(200));
        PerformMotorAction(4, 100); // RIGHT for 100ms - 犹豫右转
        vTaskDelay(pdMS_TO_TICKS(200));
        PerformMotorAction(3, 100); // LEFT for 100ms - 再次犹豫
    }

    void OnIdle() {
        if ((esp_random() % 100) < 50) { // 5% chance for random movement
            ESP_LOGI(TAG, "电机空闲: 随机动作被触发 (5%概率)");
            // Simple random movement using Application's motor control
            int random_action = (esp_random() % 4) + 1; // 1-4 for different directions
            HandleMotorActionForApplication(random_action, 60, 500, 0); // 60% speed, 500ms duration, low priority
        }
    }

    // 电机动作执行函数实现 - 使用Application的统一PWM系统
    void PerformMotorAction(int action, int duration_ms) {
        uint8_t speed_percent = 80; // 使用80%的速度进行情感表达动作

        // Emotion actions use medium priority (1) - can be interrupted by MCP commands (2) but not by lower priority
        switch (action) {
            case 1: // FORWARD
                HandleMotorActionForApplication(4, speed_percent, duration_ms, 1);
                break;
            case 2: // BACKWARD
                HandleMotorActionForApplication(2, speed_percent, duration_ms, 1);
                break;
            case 3: // LEFT
                HandleMotorActionForApplication(3, speed_percent, duration_ms, 1);
                break;
            case 4: // RIGHT
                HandleMotorActionForApplication(1, speed_percent, duration_ms, 1);
                break;
            default:
                break;
        }
    }
};

// Public wrapper functions for motor control
extern "C" void HandleMotorActionForEmotion(const char* emotion) {
    auto board = static_cast<CompactWifiBoard*>(&Board::GetInstance());
    if (emotion) {
        std::string emotion_str(emotion);
        if (emotion_str == "happy" || emotion_str == "joy") {
            board->OnHappy();
        } else if (emotion_str == "excited") {
            board->OnExcited();
        } else if (emotion_str == "sad" || emotion_str == "unhappy") {
            board->OnSad();
        } else if (emotion_str == "thinking") {
            board->OnThinking();
        } else if (emotion_str == "confused") {
            board->OnConfused();
        } else if (emotion_str == "listening" || emotion_str == "curious") {
            board->OnListening();
        } else if (emotion_str == "speaking" || emotion_str == "talking") {
            board->OnSpeaking();
        } else if (emotion_str == "wake" || emotion_str == "wakeup") {
            board->OnWakeUp();
        } else if (emotion_str == "loving") {
            board->OnLoving();
        } else if (emotion_str == "angry") {
            board->OnAngry();
        } else if (emotion_str == "surprised") {
            board->OnSurprised();
        } else {
            ESP_LOGW(TAG, "Unknown emotion: %s", emotion_str.c_str());
        }
    }
}

// Global function for idle motor movements
extern "C" void HandleMotorIdleAction(void) {
    auto board = static_cast<CompactWifiBoard*>(&Board::GetInstance());
    board->OnIdle();
}

// Global function for dance motor action
extern "C" void HandleMotorActionForDance(uint8_t speed_percent) {
    auto board = static_cast<CompactWifiBoard*>(&Board::GetInstance());
    board->MotorDance(speed_percent);
}

// ── 屏幕「文字 / 表情」模式：给 web_server 的弱符号落点 ──────────────────
extern "C" void SetChatDisplayMode(bool text_mode) {
    auto* board = static_cast<CompactWifiBoard*>(&Board::GetInstance());
    auto* oled = static_cast<OledDisplay*>(board->GetDisplay());
    if (!board->OledReady() || !oled) return;
    oled->SetChatDisplayMode(text_mode);
}

extern "C" bool IsChatTextMode() {
    auto* board = static_cast<CompactWifiBoard*>(&Board::GetInstance());
    auto* oled = static_cast<OledDisplay*>(board->GetDisplay());
    return (board->OledReady() && oled) ? oled->IsChatTextMode() : false;
}

// ── 待机壁纸（0..OledDisplay::kWallpaperCount-1）：给 web_server 的弱符号落点 ──
extern "C" void SetWallpaper(int wp) {
    auto* board = static_cast<CompactWifiBoard*>(&Board::GetInstance());
    auto* oled = static_cast<OledDisplay*>(board->GetDisplay());
    if (!board->OledReady() || !oled) return;
    oled->SetWallpaper(wp);
    Settings("display", true).SetInt("wallpaper", oled->GetWallpaper());
}

extern "C" int GetWallpaper() {
    auto* board = static_cast<CompactWifiBoard*>(&Board::GetInstance());
    auto* oled = static_cast<OledDisplay*>(board->GetDisplay());
    return (board->OledReady() && oled) ? oled->GetWallpaper() : 0;
}

extern "C" int GetWallpaperCount() {
    return OledDisplay::kWallpaperCount;
}

extern "C" const char* GetWallpaperName(int wp) {
    return OledDisplay::WallpaperName(wp);
}

// 只读诊断：回读四路电机 PWM 占空比和 GPIO 电平，供 /api/debug/motor_levels 使用。
// 只读诊断：6 脚模式下方向脚是普通 GPIO、速度在 PWMA/PWMB 两路 PWM 上。
extern "C" const char* GetMotorGpioLevelsJson() {
    static char buf[256];
#ifdef MOTOR_STBY_GPIO
    const int stby = gpio_get_level(MOTOR_STBY_GPIO);
#else
    const int stby = -1;
#endif
#if SOC_LEDC_CHANNEL_NUM >= 8
    constexpr ledc_channel_t kA = LEDC_CHANNEL_4;  // PWMA
    constexpr ledc_channel_t kB = LEDC_CHANNEL_5;  // PWMB
#else
    constexpr ledc_channel_t kA = LEDC_CHANNEL_0;
    constexpr ledc_channel_t kB = LEDC_CHANNEL_1;
#endif
    snprintf(buf, sizeof(buf),
             "{\"ain1\":%d,\"ain2\":%d,\"bin1\":%d,\"bin2\":%d,\"stby\":%d,"
             "\"d_a\":%lu,\"d_b\":%lu,\"pins\":\"L%d/%d pwm%d R%d/%d pwm%d\"}",
             gpio_get_level(MOTOR_LF_GPIO), gpio_get_level(MOTOR_LB_GPIO),
             gpio_get_level(MOTOR_RF_GPIO), gpio_get_level(MOTOR_RB_GPIO), stby,
             (unsigned long)ledc_get_duty(LEDC_LOW_SPEED_MODE, kA),
             (unsigned long)ledc_get_duty(LEDC_LOW_SPEED_MODE, kB),
             MOTOR_LF_GPIO, MOTOR_LB_GPIO, MOTOR_PWMA_GPIO,
             MOTOR_RF_GPIO, MOTOR_RB_GPIO, MOTOR_PWMB_GPIO);
    return buf;
}

// 任意脚置电平（调试用）：验证 STBY / 使能脚是高有效还是低有效。
// 只允许安全引脚，绝不碰 Flash/PSRAM/UART0。
extern "C" int SetGpioLevelByNumber(int pin, int level) {
    if (pin < 1 || pin > 48) return -1;
    if ((pin >= 22 && pin <= 37) || pin == 43 || pin == 44) return -1;
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << pin;
    io.mode = GPIO_MODE_INPUT_OUTPUT;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&io) != ESP_OK) return -2;
    gpio_set_level((gpio_num_t)pin, level ? 1 : 0);
    ESP_LOGI(TAG, "SetGpioLevelByNumber: GPIO%d = %d", pin, level ? 1 : 0);
    return 0;
}

// 运行时单脚点动：给指定 GPIO 输出一段满占空比 PWM，用于实机定位电机真实接线。
// 只在 S3（8 路 LEDC）上可用：电机占 4-7，背光占 0，这里借用通道 3。
// 返回 0 成功；-1 引脚非法；-2 通道配置失败；-3 平台不支持；-4 与电机脚冲突。
extern "C" int ProbeGpioPwm(int pin, int ms) {
#if SOC_LEDC_CHANNEL_NUM >= 8
#ifdef MOTOR_STBY_GPIO
    // 每次点动前先确保 STBY 使能为高，否则 H 桥被关掉、怎么点都不会动
    {
        gpio_config_t st = {};
        st.pin_bit_mask = 1ULL << MOTOR_STBY_GPIO;
        st.mode = GPIO_MODE_INPUT_OUTPUT;
        st.pull_down_en = GPIO_PULLDOWN_DISABLE;
        st.pull_up_en = GPIO_PULLUP_DISABLE;
        st.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&st);
        gpio_set_level(MOTOR_STBY_GPIO, 1);
    }
#endif
    if (pin < 1 || pin > 48) return -1;
    // 26-37 是 Flash / Octal PSRAM，43/44 是 UART0，绝不能驱动
    if ((pin >= 22 && pin <= 37) || pin == 43 || pin == 44) return -1;
    if (ms < 50) ms = 50;
    if (ms > 3000) ms = 3000;

    // 6 脚模式下的电机脚：方向脚是普通 GPIO，PWM 脚是 LEDC 通道。
    // 逐个点动才能在实机上确认「哪个脚驱动哪个轮子」。
    if (pin == MOTOR_LF_GPIO || pin == MOTOR_LB_GPIO ||
        pin == MOTOR_RF_GPIO || pin == MOTOR_RB_GPIO) {
        gpio_config_t dc = {};
        dc.pin_bit_mask = 1ULL << pin;
        dc.mode = GPIO_MODE_INPUT_OUTPUT;
        dc.pull_down_en = GPIO_PULLDOWN_DISABLE;
        dc.pull_up_en = GPIO_PULLUP_DISABLE;
        dc.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&dc);
        gpio_set_level((gpio_num_t)pin, 1);
        ESP_LOGI(TAG, "ProbeGpioPwm: direction pin GPIO%d HIGH for %dms", pin, ms);
        vTaskDelay(pdMS_TO_TICKS(ms));
        gpio_set_level((gpio_num_t)pin, 0);
        return 0;
    }

    int motor_ch = -1;
    if (pin == MOTOR_PWMA_GPIO)      motor_ch = 4;
    else if (pin == MOTOR_PWMB_GPIO) motor_ch = 5;
    if (motor_ch >= 0) {
        ledc_channel_t c = (ledc_channel_t)motor_ch;
        // 关键：先确保定时器与通道都已配置。若固件启动后还没执行过任何电机动作，
        // InitMotorPwm 尚未跑过，直接 set_duty 会失败、引脚完全不动
        //（曾经导致“单脚点动全都没反应”的假结论）。
        ledc_timer_config_t tcfg = {};
        tcfg.speed_mode = LEDC_LOW_SPEED_MODE;
        tcfg.duty_resolution = LEDC_TIMER_10_BIT;
        tcfg.timer_num = LEDC_TIMER_1;
        tcfg.freq_hz = 20000;
        tcfg.clk_cfg = LEDC_AUTO_CLK;
        ledc_timer_config(&tcfg);

        ledc_channel_config_t mc = {};
        mc.gpio_num = (gpio_num_t)pin;
        mc.speed_mode = LEDC_LOW_SPEED_MODE;
        mc.channel = c;
        mc.timer_sel = LEDC_TIMER_1;
        mc.duty = 0;
        mc.hpoint = 0;
        ledc_channel_config(&mc);

        uint32_t full = (1u << 10) - 1;
        ledc_set_duty(LEDC_LOW_SPEED_MODE, c, full);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, c);
        ESP_LOGI(TAG, "ProbeGpioPwm: motor pin GPIO%d (CH%d) duty=%lu for %dms",
                 pin, motor_ch, (unsigned long)full, ms);
        vTaskDelay(pdMS_TO_TICKS(ms));
        ledc_set_duty(LEDC_LOW_SPEED_MODE, c, 0);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, c);
        return 0;
    }

    ledc_channel_config_t ch = {};
    ch.gpio_num = (gpio_num_t)pin;
    ch.speed_mode = LEDC_LOW_SPEED_MODE;
    ch.channel = LEDC_CHANNEL_3;
    ch.timer_sel = LEDC_TIMER_1;
    ch.duty = 0;
    ch.hpoint = 0;
    if (ledc_channel_config(&ch) != ESP_OK) {
        ESP_LOGE(TAG, "ProbeGpioPwm: channel config failed for GPIO%d", pin);
        return -2;
    }

    uint32_t full = (1u << 10) - 1;  // 与电机一致的 10bit 满量程
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_3, full);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_3);
    ESP_LOGI(TAG, "ProbeGpioPwm: GPIO%d duty=%lu for %dms", pin, (unsigned long)full, ms);
    vTaskDelay(pdMS_TO_TICKS(ms));

    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_3, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_3);
    ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_3, 0);

    // 释放引脚，改成下拉输入，避免悬空引入干扰
#ifdef MOTOR_STBY_GPIO
    if (pin == MOTOR_STBY_GPIO) {
        // STBY 使能脚点动完必须恢复高电平，否则整片驱动被关闭
        gpio_config_t st = {};
        st.pin_bit_mask = 1ULL << pin;
        st.mode = GPIO_MODE_INPUT_OUTPUT;
        st.pull_down_en = GPIO_PULLDOWN_DISABLE;
        st.pull_up_en = GPIO_PULLUP_DISABLE;
        st.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&st);
        gpio_set_level((gpio_num_t)pin, 1);
        ESP_LOGI(TAG, "ProbeGpioPwm: restored STBY GPIO%d HIGH", pin);
        return 0;
    }
#endif
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << pin;
    io.mode = GPIO_MODE_INPUT;
    io.pull_down_en = GPIO_PULLDOWN_ENABLE;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&io);
    return 0;
#else
    (void)pin;
    (void)ms;
    return -3;
#endif
}

DECLARE_BOARD(CompactWifiBoard);
