#include "ui_i18n.hpp"

#include <cstdio>

namespace freescope::i18n {
namespace {

struct Entry {
    std::string_view en;
    std::string_view zh;
};

constexpr Entry kTable[] = {
    /* Toolbar */
    {"Undo", "撤销"},
    {"Redo", "重做"},
    {"Measure", "测量"},
    {"Zoom", "缩放"},
    {"AutoSet", "自动\n设置"},
    {"Add\nSpectrum", "添加\n频谱"},
    {"Delete", "删除"},
    {"Add\nCursor", "添加\n光标"},
    {"Run /\nStop", "运行/\n停止"},
    {"Preset", "默认\n复位"},
    {"Single", "单次"},

    /* Status header & modes */
    {"Trigger", "触发"},
    {"Horizontal", "水平"},
    {"Acquisition", "采集"},
    {"Info", "消息"},
    {"Clock", "时钟"},
    {"Auto", "自动"},
    {"Normal", "正常"},
    {"Trig'd", "已触发"},
    {"Ready", "就绪"},
    {"Stop", "停止"},
    {"Roll", "滚动"},
    {"Sample", "采样"},
    {"Peak Detect", "峰值检测"},
    {"High Res", "高分辨率"},
    {"Average", "平均"},
    {"Envelope", "包络"},
    {"Edge", "边沿"},
    {"Pulse Width", "脉宽"},
    {"Runt", "矮脉冲"},
    {"Window", "窗口"},
    {"Slew Rate", "斜率"},

    /* Navigation & dialog titles */
    {"Search", "搜索"},
    {"Vertical", "垂直"},
    {"Measurement", "测量"},
    {"Cursor", "光标"},
    {"Spectrum", "频谱"},
    {"Math", "数学"},
    {"Bus", "总线"},
    {"Settings", "设置"},
    {"Save/Recall", "存储/调出"},
    {"Keyboard", "键盘"},
    {"Standby", "待机"},

    /* Signal bar & activators */
    {"Menu", "菜单"},
    {"Ref", "参考"},
    {"Spec", "频谱"},
    {"Full", "全带宽"},
    {"20 MHz", "20 MHz"},
    {"200 MHz", "200 MHz"},

    /* Dialog sections */
    {"Setup", "基本设置"},
    {"Offsets", "偏置"},
    {"Probe", "探头"},
    {"Probe Info", "探头信息"},
    {"Other", "其他"},
    {"Label", "标签"},
    {"Advanced", "高级"},
    {"Slots", "预设槽"},
    {"Files", "文件"},
    {"Protocol", "协议"},
    {"Display", "显示"},

    /* Common buttons / toggles */
    {"On", "开"},
    {"Off", "关"},
    {"Save", "保存"},
    {"Recall", "调出"},
    {"Empty", "空"},
    {"Clear", "清空"},

    /* Vertical tiles */
    {"Show channel", "显示通道"},
    {"Vertical scale", "垂直档位"},
    {"Scale", "垂直档位"},
    {"Coupling", "耦合方式"},
    {"Invert channel", "通道反相"},
    {"Bandwidth", "带宽限制"},
    {"Termination", "输入阻抗"},
    {"Offset", "垂直偏置"},
    {"Position", "垂直位置"},
    {"Zero offset", "偏置归零"},
    {"Attenuation", "探头衰减"},
    {"Skew", "延时校准"},
    {"Channel label", "通道名称"},

    /* Horizontal tiles */
    {"Timebase", "水平时基"},
    {"Reference", "参考基准"},
    {"Delay", "触发延时"},
    {"Left", "左侧"},
    {"Center", "居中"},
    {"Right", "右侧"},
    {"Zoom enable", "开启缩放"},
    {"Zoom timebase", "缩放时基"},
    {"Zoom window", "缩放窗宽"},
    {"XY mode", "XY 模式"},

    /* Trigger tiles */
    {"Source", "信源"},
    {"Type", "类型"},
    {"Slope", "触发沿"},
    {"Level", "触发电平"},
    {"Mode", "触发模式"},
    {"Holdoff", "触发释抑"},
    {"Noise reject", "噪声抑制"},
    {"Upper level", "上门限"},
    {"Lower level", "下门限"},
    {"Pulse condition", "脉宽条件"},
    {"Pulse width", "脉冲宽度"},
    {"Rising", "上升沿"},
    {"Falling", "下降沿"},
    {"Both", "双沿"},
    {"Less", "小于"},
    {"Greater", "大于"},
    {"Equal", "等于"},

    /* Acquisition tiles */
    {"Acquisition mode", "采集模式"},
    {"Run state", "运行状态"},
    {"Average count", "平均次数"},
    {"Trigger mode", "触发模式"},
    {"History frame", "历史帧"},
    {"Memory depth", "存储深度"},

    /* Measurement tiles & types */
    {"Add measurement", "添加测量"},
    {"Clear all", "全部清除"},
    {"+ Vpp & RMS", "+ 峰峰值/有效值"},
    {"+ Freq / Rise / Duty", "+ 频率/上升/占空"},
    {"Frequency", "频率"},
    {"Period", "周期"},
    {"Peak-to-Peak", "峰峰值"},
    {"Maximum", "最大值"},
    {"Minimum", "最小值"},
    {"Amplitude", "幅值"},
    {"RMS", "有效值"},
    {"Mean", "均值"},
    {"Rise time", "上升时间"},
    {"Fall time", "下降时间"},
    {"Duty cycle", "占空比"},
    {"Freq", "频率"},
    {"Per", "周期"},
    {"Vpp", "峰峰值"},
    {"Max", "最大"},
    {"Min", "最小"},
    {"Amp", "幅值"},
    {"Rise", "上升"},
    {"Fall", "下降"},
    {"Duty", "占空"},
    {"Width", "脉宽"},

    /* Cursor tiles */
    {"Show cursor", "显示光标"},
    {"Track waveform", "跟踪波形"},
    {"Track source", "跟踪信源"},
    {"Delta", "差值"},

    /* Spectrum tiles */
    {"Show spectrum", "显示频谱"},
    {"FFT points", "FFT 点数"},
    {"Span", "扫宽"},
    {"Averaging", "频谱平均"},
    {"Reset average", "重置平均"},
    {"Max Hold", "最大保持"},
    {"Min Hold", "最小保持"},
    {"Rectangular", "矩形窗"},

    /* Math tiles */
    {"Show math", "显示数学"},
    {"Operation", "运算类型"},
    {"Source A", "通道 A"},
    {"Source B", "通道 B"},
    {"Formula", "公式"},
    {"Add", "加法"},
    {"Subtract", "减法"},
    {"Multiply", "乘法"},
    {"Divide", "除法"},
    {"Invert", "取反"},
    {"Differentiate", "微分"},
    {"Integrate", "积分"},

    /* Bus tiles */
    {"Enable bus", "开启总线"},
    {"Demo signal", "演示信号"},
    {"Baud rate", "波特率"},
    {"Threshold", "判决阈值"},
    {"Hysteresis", "迟滞电压"},
    {"Auto baud", "自动波特率"},
    {"Bit order", "位序"},
    {"Polarity", "极性"},
    {"Sample point", "采样点"},
    {"Format", "显示格式"},
    {"Search mode", "搜索模式"},
    {"Search value", "搜索值"},
    {"Next match", "下一匹配"},
    {"Inverted", "反相"},
    {"Hex", "十六进制"},
    {"Decimal", "十进制"},
    {"Any", "任意帧"},
    {"Error", "错误帧"},
    {"Value or ID", "数据或 ID"},

    /* Settings tiles */
    {"Waveform intensity", "波形亮度"},
    {"Persistence", "数字余晖"},
    {"Grid intensity", "网格亮度"},
    {"Trace style", "波形样式"},
    {"Clear persistence", "清除余晖"},
    {"Language", "语言"},
    {"Short", "短余晖"},
    {"Infinite", "无限余晖"},
    {"Vectors", "矢量连线"},
    {"Dots", "离散点"},

    /* SaveRecall & Storage tiles */
    {"Ref source", "参考源"},
    {"Show Ref", "显示参考"},
    {"Clear Ref", "清除参考"},
    {"Save PNG", "保存 PNG"},
    {"Save PDF", "保存 PDF"},
    {"Save location", "保存位置"},
    {"Refresh files", "刷新文件"},
    {"Files (int:/sd:)", "文件 (内部/SD)"},
    {"Copy Int<->SD", "内部↔SD复制"},
    {"Delete file", "删除文件"},
    {"Storage", "存储状态"},
    {"Auto (SD>Int)", "自动 (SD优先)"},
    {"Internal", "内部存储"},
    {"SD only", "仅 SD 卡"},
    {"No files", "暂无文件"},

    /* Result table, notifications, bus table, host popover */
    {"Statistics", "统计"},
    {"Item", "项目"},
    {"Current", "当前值"},
    {"StdDev", "标准差"},
    {"Count", "次数"},
    {"No configured measurements (click Add measurement in Measurement menu)",
     "暂无测量项（请在测量菜单点击添加测量）"},
    {"Notifications", "通知消息"},
    {"No notifications", "暂无通知"},
    {"Warn", "警告"},
    {"Bus Events", "总线事件"},
    {"No events", "暂无事件"},
    {"Searching", "搜索中"},
    {"Host Connection", "上位机连接"},
    {"Connect", "连接"},
    {"Reconnect", "重新连接"},
    {"Fallback Sim", "切回仿真"},
    {"Record .fsw", "录波 .fsw"},
    {"Stop REC", "停止录波"},
    {"Target IP", "目标 IP"},
    {"USB3 Dev", "USB3 设备"},
    {"Export 10M (.bin/.csv)", "导出 10M"},
    {"Resume 10M (.bin/.csv)", "续传 10M"},
    {"Hot-Unplug Sim", "热拔插演练"},
    {"Diagram Set", "波形窗"},
    {"No active channels", "无开启通道"},
    {"Autoset complete", "自动设置完成"},
    {"Preset restored", "已恢复默认设置"},
    {"Reference waveform cleared", "参考波形已清除"},
    {"Offset & H-Pos centered", "偏置与水平位置已归零"},
    {"Standby: Acquisition paused", "待机：采集已暂停"},
    {"Acquisition resumed", "采集已恢复"},

    /* Additional dialog, sample rate, quick-measure & host badge strings */
    {"Sample rate", "采样率"},
    {"Active / Max ADC", "当前 / 最大采样"},
    {"Zoom diagram", "缩放视图"},
    {"XY mode (C1/C2)", "XY 模式 (C1/C2)"},
    {"Peak-to-peak", "峰峰值"},
    {"Slew rate", "斜率"},
    {"Slew condition", "斜率条件"},
    {"Delta time", "时间差"},
    {"Decode", "协议解码"},
    {"Bit rate", "波特率"},
    {"Timing", "时序"},
    {"LSB first", "低位优先"},
    {"MSB first", "高位优先"},
    {"SPI mode", "SPI 模式"},
    {"Response bytes", "响应字节"},
    {"Filter", "搜索过滤"},
    {"Hex value or ID", "十六进制值/ID"},
    {"Search Error", "搜索错误"},
    {"Next Match", "下一匹配"},
    {"Match found", "已找到匹配"},
    {"No more matches", "无更多匹配"},
    {"Status", "状态"},
    {"Limit bandwidth", "限制带宽"},
    {"Tap to add label...", "点击添加标签..."},
    {"Simulated input", "仿真输入"},
    {"Input", "输入通道"},
    {"Clock", "时钟"},
    {"Chip select", "片选"},
    {"Abs", "绝对值"},
    {"Sqrt", "平方根"},
    {"d/dt", "微分"},
    {"SIM", "仿真"},
    {"Offline | Click for TCP", "离线 | 点击连接 TCP"},
    {"f", "频率"},
};

} // namespace

std::string_view tr(std::string_view text, bool chinese)
{
    if(!chinese || text.empty()) {
        return text;
    }
    for(const auto& e : kTable) {
        if(e.en == text) {
            return e.zh;
        }
    }
    return text;
}

FixedString<95> trDynamic(std::string_view text, bool chinese)
{
    FixedString<95> out;
    if(!chinese || text.empty()) {
        out = text;
        return out;
    }
    const auto exact = tr(text, true);
    if(exact.data() != text.data()) {
        out = exact;
        return out;
    }
    if(text.rfind("Offline | Click for ", 0) == 0 && text.size() > 20U) {
        out = "离线 | 点击连接 ";
        out.append(text.substr(20U));
        return out;
    }
    if(text.rfind("Capture Ref (", 0) == 0 && text.size() > 14U) {
        out = "捕获参考 (";
        out.append(text.substr(13U));
        return out;
    }
    if(text.rfind("Slot ", 0) == 0 && text.size() > 5U) {
        out = "预设槽 ";
        out.append(text.substr(5U));
        return out;
    }
    if(text.rfind("Hist ", 0) == 0 && text.size() > 5U) {
        out = "历史 ";
        out.append(text.substr(5U));
        return out;
    }
    if(text.rfind("Average ", 0) == 0 && text.size() > 8U) {
        out = "平均 ";
        out.append(text.substr(8U));
        return out;
    }
    if(text.rfind("Ref ", 0) == 0 && text.size() > 4U) {
        out = "参考 ";
        out.append(text.substr(4U));
        return out;
    }
    if(text.rfind("Diagram Set ", 0) == 0 && text.size() > 12U) {
        out = "波形窗 ";
        out.append(text.substr(12U));
        return out;
    }
    if(text.rfind("Reference ", 0) == 0 && text.size() > 19U &&
       text.substr(text.size() - 9U) == " captured") {
        out = "已捕获参考 ";
        out.append(text.substr(10U, text.size() - 19U));
        return out;
    }
    /* Measurement item titles like "C1 Frequency" / "M1 Peak-to-Peak" */
    if(text.size() >= 4U && (text[0] == 'C' || text[0] == 'M') && text[2] == ' ') {
        const auto metric = tr(text.substr(3U), true);
        if(metric.data() != text.substr(3U).data()) {
            out = text.substr(0U, 3U);
            out.append(metric);
            return out;
        }
    }
    out = text;
    return out;
}

} // namespace freescope::i18n
