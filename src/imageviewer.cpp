#include "imageviewer.h"

#include <QBuffer>
#include <QImageReader>

namespace {
class ImageViewer final : public Module {
public:
    explicit ImageViewer(ModuleCallbacks callbacks) : Module(std::move(callbacks)) {}

    void receive(const QString &port, const Packet &packet) override
    {
        if (port != imagePort)
            return;
        if (const auto *image = std::get_if<QImage>(&packet)) {
            if (image->isNull())
                resetInput(port);
            else
                present(*image);
        } else if (const auto *bytes = std::get_if<QByteArray>(&packet)) {
            QBuffer buffer;
            buffer.setData(*bytes);
            buffer.open(QIODevice::ReadOnly);
            QImageReader reader(&buffer);
            reader.setAutoTransform(true);
            const QImage image = reader.read();
            if (image.isNull())
                io.report("无法读取图像，请传入完整的图片数据。");
            else
                present(image);
        }
    }

    void resetInput(const QString &port) override
    {
        if (port == imagePort) {
            io.displayImage({});
            io.report("等待输入");
        }
    }

private:
    void present(const QImage &image)
    {
        io.displayImage(image);
        io.report(QString("%1 × %2 像素").arg(image.width()).arg(image.height()));
    }
};
}

ModuleDefinition imageViewerDefinition()
{
    ModuleDefinition definition{
        imageViewerType, "图形查看器", "显示图像帧或完整的 JPEG、PNG、BMP 等图片数据。",
        {{imagePort, "图像输入", DataType::ImageOrBytes}}, {}, {},
        [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
            return std::make_unique<ImageViewer>(std::move(callbacks));
        },
    };
    definition.displaysImage = true;
    return definition;
}
