#include "imageviewer.h"
#include "filemodule.h"

#include <QBuffer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QtConcurrentRun>

namespace {
class ImageViewer final : public Module {
public:
    explicit ImageViewer(ModuleCallbacks callbacks) : Module(std::move(callbacks))
    {
        QObject::connect(&fileImage, &QFutureWatcher<QImage>::finished, &fileImage, [this] {
            if (path.isEmpty() || fileImage.future().resultCount() == 0)
                return;
            const QImage image = fileImage.result();
            if (image.isNull())
                io.report(QString("无法读取图片：%1").arg(QFileInfo(path).fileName()));
            else
                present(image);
        });
    }

    void receive(const QString &port, const Packet &packet) override
    {
        if (port != imagePort)
            return;
        if (const auto *reference = std::get_if<FileReference>(&packet)) {
            loadFile(reference->path);
        } else if (const auto *image = std::get_if<QImage>(&packet)) {
            present(*image);
        } else if (const auto *bytes = std::get_if<QByteArray>(&packet)) {
            QBuffer buffer;
            buffer.setData(*bytes);
            buffer.open(QIODevice::ReadOnly);
            QImageReader reader(&buffer);
            reader.setAutoTransform(true);
            const QImage image = reader.read();
            if (image.isNull())
                io.report("无法读取图像数据");
            else
                present(image);
        }
    }

    void resetInput(const QString &port) override
    {
        if (port != imagePort)
            return;
        if (!path.isEmpty()) {
            path.clear();
            fileImage.setFuture(QFuture<QImage>{});
        }
        present({});
    }

private:
    void loadFile(const QString &nextPath)
    {
        if (nextPath == path)
            return;
        if (nextPath.isEmpty()) {
            resetInput(imagePort);
            return;
        }
        path = nextPath;
        io.displayImage({});
        io.report(QString("正在读取 %1…").arg(QFileInfo(path).fileName()));
        fileImage.setFuture(QtConcurrent::run([nextPath] {
            QImageReader reader(nextPath);
            reader.setAutoTransform(true);
            return reader.read();
        }));
    }

    void present(const QImage &image)
    {
        io.displayImage(image);
        io.report(image.isNull() ? QString("等待输入") : QString("%1 × %2 像素").arg(image.width()).arg(image.height()));
    }

    QString path;
    QFutureWatcher<QImage> fileImage;
};
}

ModuleDefinition imageViewerDefinition()
{
    ModuleDefinition definition{
        imageViewerType, "图像查看器", "显示实时图像、完整图片数据或绑定的图片文件。",
        {{imagePort, "输入", DataType::ImageOrBytes, true}}, {}, {},
        [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
            return std::make_unique<ImageViewer>(std::move(callbacks));
        },
    };
    definition.displaysImage = true;
    return definition;
}
