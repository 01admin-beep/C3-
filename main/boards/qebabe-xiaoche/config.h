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

// MX1508 四路方向脚（由实机动作反推，勿凭源码猜）：
//   先用 12/13/14/21 → 只有左轮转（说明左轮确实在 12/13）
//   后用 8/19/20/21  → 只有右轮转（说明右前轮确实在 20）
//   合并结论：左轮 = 12/13，右轮 = 20/3（3 与 qebabe 原始配置、bread 第 4 脚一致）
// GPIO3 是 strapping 脚，但原厂两块配置都把它用作右轮方向脚，这里沿用。
#define MOTOR_LF_GPIO GPIO_NUM_12   // Left Forward
#define MOTOR_LB_GPIO GPIO_NUM_13   // Left Backward
#define MOTOR_RF_GPIO GPIO_NUM_20   // Right Forward
#define MOTOR_RB_GPIO GPIO_NUM_3    // Right Backward

#endif // _BOARD_CONFIG_H_
