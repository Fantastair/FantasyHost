#include "openmv.h"

#include <QRect>
#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <iterator>

namespace {
const QString imageSection = QStringLiteral("图像与采集");
const QString colorSection = QStringLiteral("曝光与色彩");
const QString sensorSection = QStringLiteral("高级传感器");
const QString lightSection = QStringLiteral("板载灯");

// Presets exposed by the 4.x sensor API. Some cannot be used with every pixel format.
struct Resolution {
    const char *id;
    int width;
    int height;
};
constexpr Resolution resolutions[]{
    {"HQQQQVGA", 30, 20}, {"HQQQVGA", 60, 40},
    {"B64X32", 64, 32}, {"B64X64", 64, 64}, {"QQQVGA", 80, 60},
    {"QQSIF", 88, 60}, {"QQCIF", 88, 72}, {"HQQVGA", 120, 80},
    {"B128X64", 128, 64}, {"B128X128", 128, 128}, {"QQVGA2", 128, 160},
    {"QQVGA", 160, 120}, {"B160X160", 160, 160}, {"QSIF", 176, 120}, {"QCIF", 176, 144},
    {"HQVGA", 240, 160}, {"QVGA", 320, 240}, {"B320X320", 320, 320},
    {"SIF", 352, 240}, {"CIF", 352, 288}, {"HVGA", 480, 320}, {"VGA", 640, 480},
    {"WVGA", 720, 480}, {"WVGA2", 752, 480}, {"SVGA", 800, 600}, {"XGA", 1024, 768},
    {"HD", 1280, 720}, {"WXGA", 1280, 768}, {"SXGAM", 1280, 960}, {"SXGA", 1280, 1024},
    {"UXGA", 1600, 1200}, {"FHD", 1920, 1080}, {"QXGA", 2048, 1536},
    {"QHD", 2560, 1440}, {"WQXGA", 2560, 1600}, {"WQXGA2", 2592, 1944},
};

const QList<ParameterChoice> switchChoices{{"off", "关闭"}, {"on", "开启"}};
const QList<ParameterChoice> overrideChoices{{"default", "传感器默认"}, {"off", "关闭"}, {"on", "开启"}};

ParameterDefinition choice(const QString &id, const QString &label, const QString &initial,
                           const QList<ParameterChoice> &choices, const QString &section = {}, bool live = false)
{
    return {id, label, ParameterKind::Choice, initial, 0, 0, 0, live || !section.isEmpty(), false, choices, section};
}

ParameterDefinition number(const QString &id, const QString &label, double initial, double min, double max,
                           const QString &section = {}, int decimals = 0, bool live = false)
{
    return {id, label, ParameterKind::Number, initial, min, max, decimals, live || !section.isEmpty(), false, {}, section};
}

QByteArray tuple(std::initializer_list<QByteArray> values)
{
    return '(' + QList<QByteArray>(values.begin(), values.end()).join(", ") + ')';
}
}

int openMvLegacyRgbIndex(const QString &port)
{
    for (size_t index = 0; index < openMvLegacyRgbLeds.size(); ++index) {
        if (port == QLatin1String(openMvLegacyRgbLeds[index].id))
            return int(index);
    }
    return -1;
}

bool migrateOpenMvRgbSettings(QJsonObject &settings, bool hasLegacyWires)
{
    bool hadChannels = false;
    int rgb = 0;
    for (const auto &light : openMvLegacyRgbLeds) {
        const QLatin1String key(light.id);
        const QJsonValue state = settings.value(key);
        if (!state.isUndefined() && state != "on" && state != "off")
            return false;
        hadChannels |= !state.isUndefined();
        rgb = (rgb << 8) | (state == "on" ? 255 : 0);
        settings.remove(key);
    }
    if (hadChannels && !settings.contains(openMvRgb))
        settings.insert(openMvRgb, QColor::fromRgb(rgb).name());
    if (hasLegacyWires)
        settings.insert(openMvLegacyRgbInputs, "on");
    return true;
}

QList<ParameterDefinition> openMvParameters()
{
    QList<ParameterChoice> sizes;
    for (const auto &size : resolutions)
        sizes.append({size.id, QString("%1 × %2").arg(size.width).arg(size.height)});

    QList<ParameterDefinition> settings{
        {"port", "USB 串口", ParameterKind::SerialPort, QString()},
        choice("source", "采集来源", "builtin", {{"builtin", "内置采集脚本"}, {"existing", "板载脚本"}}),
        choice("startMode", "连接后", "auto", {{"auto", "立即采集"}, {"control", "等待启动信号"}}),
        number("pollInterval", "USB 轮询间隔 (ms)", openMvDefaultPollMs, 1, 2000, {}, 0, true),
        choice(openMvFrameMode, "图像输出", "on", switchChoices, {}, true),
        choice("scriptOutput", "脚本输出", "on", switchChoices, {}, true),

        choice("pixformat", "传感器像素格式", "RGB565", {{"RGB565", "RGB565 彩色"},
            {"GRAYSCALE", "灰度"}, {"BAYER", "Bayer"}, {"YUV422", "YUV422"}, {"JPEG", "传感器 JPEG"}}, imageSection),
        choice("resolution", "分辨率", "QVGA", sizes, imageSection),
        number("jpegQuality", "传感器 JPEG 质量", 60, 0, 100, imageSection),
        number("previewJpegQuality", "输出 JPEG 质量（0 自动）", 0, 0, 100, imageSection),
        number("captureFps", "传感器帧率上限 (fps)", 0, 0, 120, imageSection),
        number("captureDelay", "帧间等待 (ms)", 30, 0, 2000, imageSection),
        number("warmUp", "画面稳定时间 (ms)", 300, 0, 10000, imageSection),
        choice("hmirror", "水平镜像", "off", switchChoices, imageSection),
        choice("vflip", "垂直翻转", "off", switchChoices, imageSection),
        choice("transpose", "交换图像宽高", "off", switchChoices, imageSection),
        choice("crop", "图像裁剪", "off", switchChoices, imageSection),
        number("cropX", "裁剪 X (px)", 0, 0, 2591, imageSection),
        number("cropY", "裁剪 Y (px)", 0, 0, 2591, imageSection),
        number("cropWidth", "裁剪宽 (px)", 160, 2, 2592, imageSection),
        number("cropHeight", "裁剪高 (px)", 120, 2, 2592, imageSection),

        number("brightness", "亮度", 0, -4, 4, colorSection),
        number("contrast", "对比度", 0, -3, 3, colorSection),
        number("saturation", "饱和度", 0, -3, 3, colorSection),
        choice("exposure", "曝光", "auto", {{"auto", "自动"}, {"manual", "手动"}}, colorSection),
        number("exposureUs", "曝光时间 (µs)", 10000, 1, 1000000, colorSection),
        choice("gain", "增益", "auto", {{"auto", "自动"}, {"limited", "自动并设上限"}, {"manual", "手动"}}, colorSection),
        number("gainLimit", "增益上限 (dB)", 24, 0, 36, colorSection, 1),
        number("gainDb", "增益 (dB)", 6, 0, 36, colorSection, 1),
        choice("whiteBalance", "白平衡", "auto", {{"auto", "自动"}, {"manual", "手动"}}, colorSection),
        number("redGain", "红增益 (dB)", 60.2, 0, 72.2, colorSection, 1),
        number("greenGain", "绿增益 (dB)", 60.2, 0, 72.2, colorSection, 1),
        number("blueGain", "蓝增益 (dB)", 60.2, 0, 72.2, colorSection, 1),
        choice("nightMode", "夜间曝光", "default", overrideChoices, colorSection),
        choice("effect", "色彩效果", "normal", {{"normal", "正常"}, {"negative", "负片"}}, colorSection),
        choice("colorbar", "测试彩条", "off", switchChoices, colorSection),

        choice("lensCorrection", "镜头阴影校正", "default", overrideChoices, sensorSection),
        choice("focus", "对焦", "default", {{"default", "传感器默认"}, {"once", "启动时单次自动对焦"}}, sensorSection),
        choice("readout", "传感器读出窗口", "off", switchChoices, sensorSection),
        number("readoutX", "相对中心 X (px)", 0, -1296, 1296, sensorSection),
        number("readoutY", "相对中心 Y (px)", 0, -972, 972, sensorSection),
        number("readoutWidth", "读出窗口宽 (px)", 1280, 1, 2592, sensorSection),
        number("readoutHeight", "读出窗口高 (px)", 960, 1, 1944, sensorSection),
        choice("framebuffers", "帧缓冲模式", "auto", {{"auto", "自动"}, {"1", "单缓冲"},
            {"2", "双缓冲"}, {"3", "三缓冲"}, {"4", "视频 FIFO"}}, sensorSection),
        choice("blackLevel", "黑电平校正", "default", {{"default", "传感器默认"},
            {"on", "自动"}, {"off", "关闭自动"}, {"manual", "手动寄存器"}}, sensorSection),
        choice("disableDelays", "跳过传感器配置延时", "off", switchChoices, sensorSection),
        choice("disableFullFlush", "仅刷新当前帧缓存", "off", switchChoices, sensorSection),
    };
    const qsizetype registerPosition = settings.size() - 2;
    for (int index = 0; index < 8; ++index)
        settings.insert(registerPosition + index, number(QString("blackReg%1").arg(index),
            QString("黑电平寄存器 %1").arg(index + 1), 0, 0, 255, sensorSection));
    settings.append({openMvRgb, "RGB 颜色", ParameterKind::Color, "#000000", 0, 0, 0, true, false, {}, lightSection});
    settings.append(choice(openMvInfrared, "红外补光", "off", switchChoices, lightSection));
    settings.append({openMvLegacyRgbInputs, "旧版 RGB 接线", ParameterKind::Choice, "off",
                     0, 0, 0, false, true, switchChoices, lightSection});
    return settings;
}

bool openMvParameterVisible(const ParameterDefinition &parameter, const QJsonObject &settings)
{
    const QString &id = parameter.id;
    if (id == openMvLegacyRgbInputs)
        return false;
    if (parameter.section.isEmpty())
        return true;
    if (settings.value("source") != "builtin")
        return false;
    const QJsonValue format = settings.value("pixformat");
    if (id == "jpegQuality")
        return format == "JPEG";
    if (id == "previewJpegQuality")
        return format != "JPEG" && settings.value(openMvFrameMode) != "off";
    if (id == "transpose")
        return format != "JPEG" && format != "YUV422";
    if (id.startsWith("crop"))
        return format != "JPEG" && (id == "crop" || settings.value("crop") == "on");
    if (id.startsWith("readout"))
        return id == "readout" || settings.value("readout") == "on";
    if (id == "exposureUs")
        return settings.value("exposure") == "manual";
    if (id == "gainDb")
        return settings.value("gain") == "manual";
    if (id == "gainLimit")
        return settings.value("gain") == "limited";
    if (id == "redGain" || id == "greenGain" || id == "blueGain")
        return settings.value("whiteBalance") == "manual";
    if (id.startsWith("blackReg"))
        return settings.value("blackLevel") == "manual";
    return true;
}

QByteArray openMvCaptureScript(const QJsonObject &settings, QString &error)
{
    const auto option = [&settings](const QString &key) { return settings.value(key).toString(); };
    const auto enabled = [&option](const QString &key) { return option(key) == "on"; };
    const auto value = [&settings](const QString &key) {
        const double value = settings.value(key).toDouble();
        return QByteArray::number(value, 'f', value == int(value) ? 0 : 1);
    };
    const auto integer = [&settings](const QString &key) { return settings.value(key).toInt(); };
    const auto boolean = [](bool state) -> QByteArray { return state ? "True" : "False"; };
    const QString format = option("pixformat");
    const auto size = std::find_if(std::begin(resolutions), std::end(resolutions),
        [&option](const Resolution &item) { return option("resolution") == QLatin1String(item.id); });
    if (size == std::end(resolutions)) {
        error = "请选择有效的 OpenMV 分辨率。";
        return {};
    }

    const bool jpeg = format == "JPEG";
    const bool shortReadout = option("resolution") == "QQCIF" || option("resolution") == "QQSIF"
        || option("resolution") == "HQQQVGA" || option("resolution") == "HQQVGA";
    if ((jpeg && (size->width % 8 || size->height % 8))
        || ((shortReadout || size->width % 4) && format != "RGB565" && format != "YUV422")) {
        error = QString("OV5640 的 %1 模式不支持 %2 × %3，请调整像素格式或分辨率。")
            .arg(format).arg(size->width).arg(size->height);
        return {};
    }
    if (!jpeg && enabled("crop")) {
        const QRect crop(integer("cropX"), integer("cropY"), integer("cropWidth"), integer("cropHeight"));
        if (!QRect(0, 0, size->width, size->height).contains(crop)) {
            error = "OpenMV 图像裁剪超出了所选分辨率。";
            return {};
        }
    }
    if (enabled("readout")) {
        const int width = integer("readoutWidth");
        const int height = integer("readoutHeight");
        if (width < size->width || height < size->height
            || std::abs(integer("readoutX")) > (2592 - width) / 2
            || std::abs(integer("readoutY")) > (1944 - height) / 2) {
            error = "读出窗口必须容纳所选分辨率，且位于 2592 × 1944 的传感器范围内。";
            return {};
        }
    }

    QByteArray script =
        "import sensor, time\n"
        "def setup(name, *args, **kwargs):\n"
        "    try:\n"
        "        if getattr(sensor, name)(*args, **kwargs) is False:\n"
        "            raise RuntimeError('setting rejected')\n"
        "    except Exception as err:\n"
        "        raise RuntimeError(name + ': ' + str(err))\n";
    const auto call = [&script](const QByteArray &function, const QByteArray &args) {
        script += "setup('" + function + "', " + args + ")\n";
    };
    if (enabled("disableDelays"))
        call("disable_delays", "True");
    else
        script += "if hasattr(sensor, 'disable_delays'):\n"
                  "    sensor.disable_delays(False)\n";
    script += "sensor.reset()\n";
    if (enabled("disableFullFlush"))
        call("disable_full_flush", "True");
    call("set_pixformat", "sensor." + format.toLatin1());
    call("set_framesize", "sensor." + QByteArray(size->id));
    if (enabled("readout"))
        call("ioctl", "sensor.IOCTL_SET_READOUT_WINDOW, "
            + tuple({value("readoutX"), value("readoutY"), value("readoutWidth"), value("readoutHeight")}));
    if (!jpeg && enabled("crop"))
        call("set_windowing", tuple({value("cropX"), value("cropY"), value("cropWidth"), value("cropHeight")}));
    if (format != "JPEG" && format != "YUV422" && enabled("transpose"))
        call("set_transpose", "True");
    if (enabled("hmirror"))
        call("set_hmirror", "True");
    if (enabled("vflip"))
        call("set_vflip", "True");
    if (option("framebuffers") != "auto")
        call("set_framebuffers", option("framebuffers").toLatin1());
    if (integer("captureFps"))
        call("set_framerate", value("captureFps"));
    if (jpeg)
        call("set_quality", value("jpegQuality"));
    if (integer("brightness"))
        call("set_brightness", value("brightness"));
    if (integer("contrast"))
        call("set_contrast", value("contrast"));
    if (integer("saturation"))
        call("set_saturation", value("saturation"));
    if (option("exposure") == "manual")
        call("set_auto_exposure", "False, exposure_us=" + value("exposureUs"));
    if (option("gain") == "manual")
        call("set_auto_gain", "False, gain_db=" + value("gainDb"));
    if (option("gain") == "limited")
        call("set_auto_gain", "True, gain_db_ceiling=" + value("gainLimit"));
    if (option("whiteBalance") == "manual")
        call("set_auto_whitebal", "False, rgb_gain_db=" + tuple({value("redGain"), value("greenGain"), value("blueGain")}));
    if (option("nightMode") != "default")
        call("ioctl", "sensor.IOCTL_SET_NIGHT_MODE, " + boolean(enabled("nightMode")));
    if (option("effect") == "negative")
        call("set_special_effect", "sensor.NEGATIVE");
    if (enabled("colorbar"))
        call("set_colorbar", "True");
    if (option("lensCorrection") != "default")
        call("set_lens_correction", boolean(enabled("lensCorrection")) + ", 0, 0");
    if (option("blackLevel") == "manual") {
        QList<QByteArray> regs;
        for (int index = 0; index < 8; ++index)
            regs.append(value(QString("blackReg%1").arg(index)));
        call("set_auto_blc", "False, regs=(" + regs.join(", ") + ')');
    } else if (option("blackLevel") != "default") {
        call("set_auto_blc", boolean(enabled("blackLevel")));
    }
    if (integer("warmUp"))
        script += "sensor.skip_frames(time=" + value("warmUp") + ")\n";
    if (option("focus") == "once")
        call("ioctl", "sensor.IOCTL_TRIGGER_AUTO_FOCUS");

    const int outputPixels = !jpeg && enabled("crop") ? integer("cropWidth") * integer("cropHeight") : size->width * size->height;
    const bool adaptiveLargeFrame = !jpeg && !integer("previewJpegQuality") && outputPixels > 4 * 1024 * 1024;
    if (adaptiveLargeFrame)
        script += "quality = 32\n";
    script += R"py(from pyb import LED, Timer, USB_VCP
usb = USB_VCP()
red, green, blue, infrared = (LED(1), LED(2), LED(3), LED(4))
red_on, green_on, blue_on = red.on, green.on, blue.on
red_off, green_off, blue_off = red.off, green.off, blue.off
rgb = (0, 0, 0)
rgb_timer = None
rgb_channels = ()
rgb_period = 0
led_data = b''

def start_rgb_period(_):
    (red_on if rgb[0] else red_off)()
    (green_on if rgb[1] else green_off)()
    (blue_on if rgb[2] else blue_off)()

def end_red_pulse(_):
    if rgb[0] < 255:
        red_off()

def end_green_pulse(_):
    if rgb[1] < 255:
        green_off()

def end_blue_pulse(_):
    if rgb[2] < 255:
        blue_off()

def set_lights(value):
    global rgb, rgb_timer, rgb_channels, rgb_period
    if value & 0x1000000:
        infrared.on()
    else:
        infrared.off()
    levels = ((value >> 16) & 255, (value >> 8) & 255, value & 255)
    if any(0 < level < 255 for level in levels):
        rgb = levels
        if rgb_timer is None:
            rgb_timer = Timer(5, freq=250)
            rgb_period = rgb_timer.period() + 1
            callbacks = (end_red_pulse, end_green_pulse, end_blue_pulse)
            rgb_channels = tuple(rgb_timer.channel(index + 1, Timer.OC_TIMING,
                                 compare=rgb_period // 2, callback=callbacks[index]) for index in range(3))
            rgb_timer.callback(start_rgb_period)
        for index, level in enumerate(levels):
            compare = rgb_period * level // 255 if 0 < level < 255 else rgb_period // 2
            rgb_channels[index].compare(compare)
    else:
        if rgb_timer is not None:
            rgb_timer.deinit()
            rgb_timer = None
            rgb_channels = ()
        rgb = levels
        start_rgb_period(None)

def service_leds():
    global led_data
    data = usb.read(32)
    if not data:
        return
    led_data = (led_data + data)[-64:]
    while b'\n' in led_data:
        command, led_data = led_data.split(b'\n', 1)
        if len(command) != 9 or command[:2] != b'!L':
            continue
        try:
            lights = int(command[2:], 16)
        except ValueError:
            continue
        set_lights(lights)
        usb.write(b'+L' + command[2:] + b'\n')

set_lights(0)
try:
    print('FantasyHost camera ready')
    while True:
        service_leds()
)py";
    if (adaptiveLargeFrame) {
        // Keep 5 MP preview transfers small enough for the full-speed USB CDC link.
        script += "        frame = sensor.snapshot().compress(quality=quality)\n"
                  "        size = frame.size()\n"
                  "        if size > 196608:\n"
                  "            quality = max(10, quality - 5)\n"
                  "        elif size < 131072:\n"
                  "            quality = min(45, quality + 1)\n";
    } else if (!jpeg && integer("previewJpegQuality"))
        script += "        sensor.snapshot().compress(quality=" + value("previewJpegQuality") + ")\n";
    else
        script += "        sensor.snapshot()\n";
    // Even with the capture delay disabled, yield to USB processing between snapshots.
    const QByteArray delay = QByteArray::number(std::max(1, integer("captureDelay")));
    script += "        deadline = time.ticks_add(time.ticks_ms(), " + delay + ")\n"
              "        remaining = time.ticks_diff(deadline, time.ticks_ms())\n"
              "        while remaining > 0:\n"
              "            time.sleep_ms(min(remaining, 10))\n"
              "            service_leds()\n"
              "            remaining = time.ticks_diff(deadline, time.ticks_ms())\n"
              "finally:\n"
              "    set_lights(0)\n";
    return script;
}
