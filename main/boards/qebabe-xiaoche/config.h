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

// 电机驱动实际是 TB6612 型 6 脚模式（方向脚 + 两路 PWM + STBY），不是纯 4 输入 MX1508。
// 依据（全部来自实机）：
//   只驱动 4 个方向脚 → 两轮都不动（缺 PWMA/PWMB 使能）
//   (12,14) 高、(8,20) 高时分别只有左轮、右轮转 → 每侧还需各自的 PWM 脚
//   出厂日志正好是 7 个控制脚："left: %d/%d, right: %d/%d, stby: %d, pwma: %d, pwmb: %d"
// 左：AIN1=12  AIN2=13  PWMA=14
// 右：BIN1=20  BIN2=19  PWMB=8
// 注意：19/20 是 USB D-/D+，占用后 USB 串口日志会消失（原厂也是这么占的）。
#define MOTOR_LF_GPIO GPIO_NUM_12    // 左 AIN1
#define MOTOR_LB_GPIO GPIO_NUM_13    // 左 AIN2
#define MOTOR_RF_GPIO GPIO_NUM_20    // 右 BIN1
#define MOTOR_RB_GPIO GPIO_NUM_19    // 右 BIN2
#define MOTOR_PWMA_GPIO GPIO_NUM_14  // 左路 PWM 调速
#define MOTOR_PWMB_GPIO GPIO_NUM_8   // 右路 PWM 调速
#define MOTOR_STBY_GPIO GPIO_NUM_3   // 使能脚，必须常高

#endif // _BOARD_CONFIG_H_
