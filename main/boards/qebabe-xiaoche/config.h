#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// 如果使用 Duplex I2S 模式，请注释下面一行
#define AUDIO_I2S_METHOD_SIMPLEX

#ifdef AUDIO_I2S_METHOD_SIMPLEX

#define AUDIO_I2S_MIC_GPIO_WS   GPIO_NUM_4
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_5
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_7
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_15
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_16

#else

#define AUDIO_I2S_GPIO_WS GPIO_NUM_4
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_5
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_7

#endif


#define BUILTIN_LED_GPIO        GPIO_NUM_48
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define TOUCH_BUTTON_GPIO       GPIO_NUM_47
#define VOLUME_UP_BUTTON_GPIO   GPIO_NUM_40
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_39

// 实测 OLED 接线：SDA=GPIO2 / SCL=GPIO1（运行时仍会 NVS 缓存 + 安全扫描）
#define DISPLAY_SDA_PIN GPIO_NUM_2
#define DISPLAY_SCL_PIN GPIO_NUM_1
#define DISPLAY_WIDTH   128

#if CONFIG_OLED_SSD1306_128X32
#define DISPLAY_HEIGHT  32
#elif CONFIG_OLED_SSD1306_128X64
#define DISPLAY_HEIGHT  64
#elif CONFIG_OLED_SH1106_128X64
#define DISPLAY_HEIGHT  64
#define SH1106
#else
#error "未选择 OLED 屏幕类型"
#endif

#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y true


// A MCP Test: Control a lamp
#define LAMP_GPIO GPIO_NUM_18

// MX1508 四路方向脚（实机结论）：
//   A) 12/13/14/21  → 左轮转、右轮不转（当前采用，且不占用 USB 脚，串口日志可用）
//   B) 8/19/20/21   → 右轮转、左轮不转（20 是 USB D+，占用后串口日志消失）
//   C) 12/13/20/3   → 两轮都不转（3 被驱动后整片驱动失效）
// 注意：19/20 是 USB D-/D+，一旦被电机占用，USB 串口日志会消失，排查会变盲。
// 所以这里固定用 12/13/14/21，先靠串口日志定位右侧为什么不动。
#define MOTOR_LF_GPIO GPIO_NUM_12   // Left Forward
#define MOTOR_LB_GPIO GPIO_NUM_13   // Left Backward
#define MOTOR_RF_GPIO GPIO_NUM_14   // Right Forward
#define MOTOR_RB_GPIO GPIO_NUM_21   // Right Backward
// STBY 使能脚暂不驱动：原厂 3 号脚被证明不能由固件驱动（拉低后两轮全停），
// 交给硬件上拉；等串口日志确认后再决定是否补。
// #define MOTOR_STBY_GPIO GPIO_NUM_3

#endif // _BOARD_CONFIG_H_
