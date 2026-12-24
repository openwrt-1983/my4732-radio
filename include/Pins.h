/**
 * @file Pins.h
 * @brief My4732Radio 引脚集中定义（LilyGo T-Display S3 + SI4732）
 *
 * 来源：esp32-test3-mini4732 实测项目（见 docs/硬件资源.md）。
 * 变更引脚必须同步更新 项目规范.md 第 4.2 节和 docs/硬件资源.md。
 */
#pragma once

/* ---- 板载屏 ST7789 170×320，8-bit i80 并口（LCD_CAM）---- */
#define PIN_LCD_CS 6
#define PIN_LCD_DC 7
#define PIN_LCD_WR 8
#define PIN_LCD_RD 9
#define PIN_LCD_RST 5
#define PIN_LCD_D0 39
#define PIN_LCD_D1 40
#define PIN_LCD_D2 41
#define PIN_LCD_D3 42
#define PIN_LCD_D4 45
#define PIN_LCD_D5 46
#define PIN_LCD_D6 47
#define PIN_LCD_D7 48
#define PIN_LCD_BL 38     /* 背光，LEDC PWM 调光 */

/* ---- 电源 ---- */
#define PIN_RADIO_EN 15   /* 收音机电源使能（RADIO_EN），高电平开机。2026-10-26 用户定案：
                             仅控制收音机 SI4732 电源轨，不控制屏幕（旧登记"屏/收音机电源
                             使能 PIN_POWER_ON"作废；LCD 不在此轨）。运行期 FM 关闭即拉低
                             硬断电（docs/RADIO_EN硬下电方案.md）；深睡经 RTC pad hold 拉低 */
#define PIN_AMP_EN 10     /* 功放使能，高电平开启。2026-11-05 用户口述定案：IO10 直连
                              NS4160 的 CTRL 脚——"高电平开启"即 CTRL 本征语义（高=工作，
                              **低≥100μs=关断**）；CTRL 另含一线脉冲模式控制（docs/功放AB-D
                              模式控制方案.md）：1 个上升沿(低凹槽回高)=AB类，连续 2 个=D类 */

/* ---- NS4160 功放 AB/D 模式一线脉冲参数（docs/功放AB-D模式控制方案.md v2）----
 * 手册 NS4160 Dec.2018 V1.0 p4/p9：脉冲高/低宽度均须 1~12μs；低电平 ≥100μs 会被
 * 判为关断（模式不记忆，关断后必须重新设置）。取 5μs=窗口正中（两侧裕量 ×2.4）。 */
#define PIN_AMP_CTRL PIN_AMP_EN /* 别名：模式脉冲通道与功放使能同脚（纯自文档） */
#define AMP_PULSE_US 5          /* 单段脉冲高/低宽度（μs，须落在 1~12 内） */
#define AMP_PULSE_N_MAX 2       /* 单次补脉冲上限（D类=2 个上升沿） */

/* ---- 板载按键（自定义板 2026-09-26 用户确认：仅 SW1=EN 复位键、SW2=GPIO0 两个内部
 * 按键；标准 T-Display-S3 的 POWER 键(GPIO14)在本板不存在——IO14 实际接 PCM5102_EN，
 * 旧登记"PIN_BTN_2=14"作废，音量-键由拨轮/菜单承担）。
 * 注：GPIO0 原为 BOOT 键（音量+），2026-10-23 起 BOOT 音量+ 已下线，GPIO0 改作
 * 物理键3（见下），本脚仍保留为深睡唤醒源（ext1 mask）。---- */
#define PIN_BTN_1 0       /* BOOT 键（SW2，丝印 BOOT）；= 物理键3（2026-10-29 终审定案），
                             深睡 ext1 唤醒源（与 PIN_KEY_3 同脚，HwKeys 侧有 static_assert 钉死） */

/* ---- 新主板四物理按键（引脚登记 2026-10-29 用户终审定案；docs/物理按键与全场景绑定方案.md v1.3）----
 * 键1 = TX(GPIO43) / 键2 = RX(GPIO44) / 键3 = GPIO0 / 键4 = IO21（与拨轮按压共用）。
 * **登记修正史（防止第四次翻烧饼，全文不得删）**：
 *  - 2026-10-23 初版：按口述登记 键2=RX、键3=GPIO0；
 *  - 2026-10-23"第二次修正"：因"真机实测长按搜台方向全局反向"对调为 键2=GPIO0、键3=RX
 *    （commit cede1ee，v2.23.190）——**该判定已被 10-29 终审推翻**：当时判据（UI 动作方向反推
 *    接线）不可靠，同期 ETM 拨轮方向亦有 UI 层漂移（RadioUiTools.cpp 10-28 注释），互相污染；
 *  - **2026-10-29 终审**：用户依实机对比定案 键2=RX44、键3=GPIO0（即最初口述版正确），
 *    本表据此登记。**禁令：禁止仅凭 UI 动作方向反推接线；唯一裁决=原始 GPIO 电平实测**
 *    （按 43/44/0 各对地短接看串口 [KEYRAW] 打印）；方向异常先查四层——绑定表/NVS 覆盖→
 *    页 keyRaw/上下文→拨轮 invert/搜索方向逻辑→最后才怀疑引脚。
 * **键4 不在此表登记**：它就是拨轮中键，手势由 DialEncoder 产出，HwKeys 绝不采该脚
 * （同脚双路识别会双派发：拨轮说"开菜单"、键4 说"返回"→ 互相打架）。
 * 电平假设：按下接地 + 内部上拉（低电平有效），hwKeysBegin 统一 pinMode(INPUT_PULLUP)。
 * 43/44 = U0TXD/U0RXD：console 已走 USB CDC（ARDUINO_USB_CDC_ON_BOOT=1）故不被串口
 * 占用；若新板这两脚另挂 USB-TTL 桥，按键须串 1k~4.7kΩ 限流电阻（现键2=RX44 适用）。
 * GPIO0（物理键3）是 strapping 脚：运行时作普通输入无碍，但按住上电会进下载模式。
 * 键1/键2(GPIO44) 不参与深睡唤醒（ESP32-S3 的 ext1 仅支持 RTC IO = GPIO0~21）；
 * 深睡唤醒源 = GPIO0（键3）+ IO21（键4），见 SleepTimer。 */
#define PIN_KEY_1 43
#define PIN_KEY_2 44
#define PIN_KEY_3 0

/* ---- 拨轮编码器（上/下/按压；mini4732 同款接法，2026-09-23 实测确认）----
 * 低电平有效 + 内部上拉。实物顺时针解码为负，方向取反在 lib/DialEncoder 的
 * invert 参数（main.cpp 传 true，2026-09-23 实测验证）。
 * 注意：GPIO 2/21 在标准 T-Display-S3 上属触摸 CST816S，本实物未启用触摸，
 * 编码器占用（见 docs/硬件资源.md 3.1/6 节）。 */
#define PIN_ENC_A 2       /* A 相（mini4732 KEY_LEFT_PIN） */
#define PIN_ENC_B 1       /* B 相（mini4732 KEY_RIGHT_PIN） */
#define PIN_ENC_PUSH 21   /* 按压（mini4732 KEY_PUSH_PIN） */

/* ---- 电池检测 ---- */
#define PIN_BAT_VOLT 4    /* ADC1_CH3；板载分压软件还原，系数 ×2.000（理论分压比，
                             2026-10-09 万用表 14 点实测标定；旧 1.907 系 USB 在位污染值，
                             显示低估 4~7%）；>4250mV 判未接电池；
                             充电无硬件状态脚，软判定见 lib/Battery battery_charging() */

/* ---- SI4732 收音机 ---- */
#define PIN_SI4732_SDA 18
#define PIN_SI4732_SCL 17
#define PIN_SI4732_RST 16   /* SI4732 复位（库 reset 脉冲；原作项目 rx.setup(16,FM) 验证） */
/* 全系统硬件静音脚（2026-11-03 用户定案正名，原宏名 PIN_SI4732_MUTE 退役——它不是
 * 只控 SI4732 静音，而是罩住功放整条音频链：SI4732 模拟输出与 PCM5102 输出共同下游
 * 的功放 MUTE 线）。高=静音/低=出声；初始化后必须保持 LOW，否则全系统无声。
 * 库 setAudioMute（SI4735.cpp:1849 RX_HARD_MUTE）自注不能消上电爆音，需外部静音
 * 电路——本脚正是项目内一切防暴音窗（Radio extMute/cast/OTA、NetRadio 暂停窗）
 * 的物理落点。docs/音频推送终极形态方案.md §6.1「硬件静音」唯一所指 */
#define PIN_SYS_MUTE 3

/* ---- PCM5102 I2S DAC（网络收音机；docs/网络收音机方案.md v1.1）----
 * 三线标准 I2S 主发；GPIO11/12/13 同时是 core 板级默认 SPI(MOSI/SCK/MISO)
 * 引脚，本工程未调用 SPI.begin() 不冲突，将来用 SPI 需改默认配置。
 * EN=IO14：**PCM5102 电源控制使能（经外部控制电路）**——2026-10-14 用户口述
 * 纠正：此前登记「XSMT 软静音」是错误的。附录 F 会话化（2.23.83 定稿）：不在
 * 播=低（省电）/起播=高，**低→高翻转后必须 100ms 上电稳定窗**（芯片稳定后再
 * 起播，netDacPower 内建）；SCK 接 GND 走内部 PLL。 */
#define PIN_I2S_DOUT 11   /* PCM5102 DIN */
#define PIN_I2S_BCLK 12   /* PCM5102 BCK */
#define PIN_I2S_LRC 13    /* PCM5102 LCK/WS */
#define PIN_PCM5102_EN 14 /* PCM5102 电源使能（外部控制电路）：高=上电；低→高翻转后需 100ms 稳定窗 */

/* ---- 背光 LEDC 参数 ---- */
#define BL_LEDCH 1        /* LEDC 通道（core3 ledcAttach 按引脚自动分配，此宏仅存档） */
#define BL_FREQ_HZ 25000  /* PWM 频率。2026-11-01 真机实证 5kHz→25kHz 根修背光底噪：
                             5kHz PWM 使背光 LED 电流断续，3.3V 轨纹波耦合进功放，
                             播放中（功放会话化开启后）出高频底噪；亮度 100%（duty=255
                             恒高无 PWM）时噪声消失=用户真机 T1 实锤。25kHz 超人耳上限
                             （≤16~18k），8bit 下 25k×256=6.4MHz ≪ APB 80MHz 分频可行 */
#define BL_RESOLUTION 8   /* 8 bit 占空比 0~255 */
#define BL_DUTY_DEFAULT 160
