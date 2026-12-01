#include "filemodule.h"

namespace {
class FileModule final : public Module {
public:
    explicit FileModule(ModuleCallbacks callbacks) : Module(std::move(callbacks)) {}

    std::optional<FileReference> fileReference() const override
    {
        const QString path = parameters.value(filePathParameter).toString();
        if (path.isEmpty())
            return std::nullopt;
        return FileReference{path};
    }

    std::optional<Packet> currentOutput(const QString &port) const override
    {
        if (port == fileReadPort) {
            if (const auto reference = fileReference())
                return Packet{*reference};
        }
        return std::nullopt;
    }

private:
    void parametersChanged(const QJsonObject &previous) override
    {
        if (previous.value(filePathParameter) == parameters.value(filePathParameter))
            return;
        if (const auto reference = currentOutput(fileReadPort))
            io.publish(fileReadPort, *reference);
        else
            io.clearOutput(fileReadPort);
    }
};
}

ModuleDefinition fileDefinition()
{
    return {fileModuleType, "文件", "向相连模块提供绑定的文件路径。",
        {{fileWritePort, "写入", DataType::FileWrite}}, {{fileReadPort, "读出", DataType::FileRead}}, {
            {filePathParameter, "文件路径", ParameterKind::Path, QString(), 0, 4096, 0, true, false, {}},
        }, [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
            return std::make_unique<FileModule>(std::move(callbacks));
        }};
}
