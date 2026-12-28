#include "scriptmanager.h"

ScriptManager *scriptManager = nullptr;

ScriptManager::ScriptManager(QObject *parent)
    : QObject(parent)
{
}

ScriptManager::~ScriptManager() {
    saveScripts();
}

ScriptManager *ScriptManager::getInstance() {
    if(!scriptManager) {
        scriptManager = new ScriptManager();
        scriptManager->readScripts();
    }
    return scriptManager;
}

void ScriptManager::runScript(const QString &scriptName, const std::shared_ptr<Image> &img) {
    auto it = scripts.find(scriptName);
    if(it != scripts.end()) {
        const Script &script = it.value();
        if(script.command.isEmpty())
            return;
        QProcess exec(this);

        auto arguments = splitCommandLine(script.command);
        // 纯空格 / "" 之类命令切分后为空表, takeAt(0) 越界
        if(arguments.isEmpty() || arguments.first().isEmpty()) {
            emit error(tr("Script command is empty."));
            return;
        }
        processArguments(arguments, img);
        QString program = arguments.takeAt(0);

        if(script.blocking) {
            exec.start(program, arguments);
            if(!exec.waitForStarted()) {
                qDebug() << "Unable not run application/script." << program << " Make sure it is an executable.";
            }
            exec.waitForFinished(10000);
        } else {
            if(!exec.startDetached(program, arguments)) {
                QFileInfo fi(program);
                QString errorString;
                if(fi.isFile() && !fi.isExecutable())
                     errorString = "Error:  " + program + "  is not an executable.";
                else
                    errorString = "Error: unable run application/script. See README for working examples.";
                emit error(errorString);
                qWarning() << errorString;
            }
        }
    } else {
        qDebug() << "[ScriptManager] File " << scriptName << " does not exist.";
    }
}

QString ScriptManager::runCommand(const QString& cmd) {
    QStringList cmdSplit = splitCommandLine(cmd);
    if(cmdSplit.isEmpty() || cmdSplit.first().isEmpty())
        return QString();
    return runCommand(cmdSplit.takeAt(0), cmdSplit);
}

QString ScriptManager::runCommand(const QString& program, const QStringList& args) {
    QProcess exec;
    exec.start(program, args);
    if(!exec.waitForFinished(2000)) {
        exec.kill();
        exec.waitForFinished(1000);
    }
    return exec.readAllStandardOutput();
}

void ScriptManager::runCommandDetached(const QString& cmd) {
    QStringList cmdSplit = splitCommandLine(cmd);
    if(cmdSplit.isEmpty() || cmdSplit.first().isEmpty())
        return;
    runCommandDetached(cmdSplit.takeAt(0), cmdSplit);
}

void ScriptManager::runCommandDetached(const QString& program, const QStringList& args) {
    QProcess::startDetached(program, args);
}

// TODO: what if filename contains one of the tags?
void ScriptManager::processArguments(QStringList &cmd, const std::shared_ptr<Image> &img) const {
    for (auto& i : cmd) {
        if(img && i.contains("%file%"))
            i.replace("%file%", img->filePath());
#ifdef __WIN32
        // force "\" as a directory separator
        if(i.contains('/')) {
            i.replace('/', '\\');
            i.replace("\\\\", "\\");
        }
#endif
    }
}

// thanks stackoverflow
QStringList ScriptManager::splitCommandLine(const QString &cmdLine) {
    QStringList list;
    QString arg;
    arg.reserve(cmdLine.size());
    // tokenStarted 区分「无参数」与「空参数」: "" 应保留为一个空参数,
    // 否则纯 "" 命令切分后为空表, 调用方 takeAt(0) 越界
    bool tokenStarted = false;
    enum State : std::uint8_t { Idle, Arg, QuotedArg } state = Idle;

    for (QChar c : cmdLine) {
        switch (state) {
        case Idle:
            if(c == '"') {
                state = QuotedArg;
                tokenStarted = true;
            } else if (!c.isSpace()) {
                arg += c;
                state = Arg;
                tokenStarted = true;
            }
            break;
        case Arg:
            if(c == '"')
                state = QuotedArg;
            else if(!c.isSpace())
                arg += c;
            else {
                list << arg;
                arg.clear();
                tokenStarted = false;
                state = Idle;
            }
            break;
        case QuotedArg:
            if(c == '"')
                state = Arg;
            else
                arg += c;
            break;
        }
    }
    if(tokenStarted)
        list << arg;
    return list;
}


bool ScriptManager::scriptExists(const QString& scriptName) const {
    return scripts.contains(scriptName);
}

void ScriptManager::readScripts() {
    settings->readScripts(scripts);
}

void ScriptManager::saveScripts() {
    settings->saveScripts(scripts);
}

// replaces if it already exists
void ScriptManager::addScript(const QString& scriptName, const Script& script) {
    if(scripts.contains(scriptName)) {
        qDebug() << "[ScriptManager] Replacing script" << scriptName;
    }
    scripts.insert(scriptName, script);
}

void ScriptManager::removeScript(const QString& scriptName) {
    scripts.remove(scriptName);
}

const QHash<QString, Script>& ScriptManager::allScripts() const {
    return scripts;
}

const QList<QString> ScriptManager::scriptNames() const {
    return scripts.keys();
}

const Script& ScriptManager::getScript(const QString& scriptName) const {
    auto it = scripts.constFind(scriptName);
    if(it != scripts.cend())
        return it.value();
    static const Script nullScript;
    return nullScript;
}
