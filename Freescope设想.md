Freescope:

主控ZYNQ7020-2 400pin+PS 1颗或者2颗 4Gb DDR3内存 你尽量考虑1颗内存

ZYNQ7020带FLASH，带PS网口

单 HMCAD1511 ADC（目前为单）  10对LVDS

使用LT9211C的LVDS转MIPI来驱动MIPI屏幕    10对LVDS

使用CH32H417WEU6的USB3.x来进行zynq7020和电脑的信息传输    30多根线





外置单片机STM32配置如：

ADC_CSN,ADC_SDA,ADC_CLK,ADC_RSN,PD (1.8V)

LT9211C的IIC  /INT  

触摸芯片的IIC /INT/RST

2个ADC前端的TERM /ATTEN/DCorAC开关

DAC的IIC

外置实体按键

需要单片机引出SPI/IIC与ZYNQ7020的PS交互配置



UI参考：

R&S类型示波器，会有实体物理按键，但是没有这么多选件，比如逻辑选件等，像类似照相保存这种按键我应该也不会设置实体按键，我的实体按键是平时用得比较多，比如旋钮这些，图片可见UI参考.png

适配我的屏幕！

可以先在我的电脑上先用C/C++模拟模拟出来







