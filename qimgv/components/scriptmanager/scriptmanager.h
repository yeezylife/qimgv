#pragma once

#include <QObject>
#include <QHash>
#include <QStringList>
#include <QProcess>
#include <memory>
#include "utils/script.h"
#include "sourcecontainers/image.h"
#include "settings.h"

class ScriptManager : public QObject {
    Q_OBJECT
public:
    static ScriptManager* getInstance();
    ~ScriptManager();
    void runScript(const QString &scriptName, const std::shared_ptr<Image> &img);
    static QString runCommand(const QString& cmd);
    static void runCommandDetached(const QString& cmd);
    // 参数表形式: 路径等外部输入不经字符串切分, 无注入/空格切分问题
    static QString runCommand(const QString& program, const QStringList& args);
    static void runCommandDetached(const QString& program, const QStringList& args);
    bool scriptExists(const QString& scriptName) const;
    void readScripts();
    void saveScripts();
    void removeScript(const QString& scriptName);
    const QHash<QString, Script>& allScripts() const;
    const QList<QString> scriptNames() const;
    const Script& getScript(const QString& scriptName) const;
    void addScript(const QString& scriptName, const Script& script);
    static QStringList splitCommandLine(const QString& cmdLine);

signals:
    void error(const QString& message);

private:
    explicit ScriptManager(QObject *parent = nullptr);
    QHash<QString, Script> scripts; // <name, script>
    void processArguments(QStringList& cmd, const std::shared_ptr<Image> &img) const;
};

extern ScriptManager *scriptManager;
