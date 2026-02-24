#include "../h/LogViewer.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFileDialog>
#include <QMessageBox>
#include <QInputDialog>
#include <QCheckBox>
#include <QGroupBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTextCursor>
#include <QTextCharFormat>
#include <QTextBlock>
#include <QFont>
#include <QFontMetrics>
#include <QFileInfo>
#include <QtConcurrent/QtConcurrent>
#include <QApplication>
#include <algorithm>
#include <functional>

LogViewer::LogViewer(QWidget *parent)
    : QMainWindow(parent)
    , m_mappedData(nullptr)
    , m_fileSize(0)
    , m_lineCache(CACHE_SIZE)
{
    setupUI();
    m_lineOffsets.reserve(1000000);
}

LogViewer::~LogViewer()
{
    // 取消正在进行的搜索
    m_cancelSearch.store(1);
    if (m_currentSearch.isRunning()) {
        m_currentSearch.waitForFinished();
    }

    // 清理内存映射
    if (m_mappedData) {
        m_file.unmap(m_mappedData);
        m_mappedData = nullptr;
    }
    if (m_file.isOpen()) {
        m_file.close();
    }
}

void LogViewer::setupUI()
{
    setWindowTitle("Log Viewer - 高性能日志查看器");
    resize(1400, 900);

    QWidget* centralWidget = new QWidget(this);
    setCentralWidget(centralWidget);

    QVBoxLayout* mainLayout = new QVBoxLayout(centralWidget);

    // 顶部工具栏
    QHBoxLayout* toolbarLayout = new QHBoxLayout();

    m_openButton = new QPushButton("打开文件", this);
    m_searchButton = new QPushButton("搜索", this);
    m_cancelButton = new QPushButton("取消", this);
    m_cancelButton->setEnabled(false);
    m_clearButton = new QPushButton("清除所有", this);
    m_removePatternButton = new QPushButton("移除模式", this);

    m_searchInput = new QLineEdit(this);
    m_searchInput->setPlaceholderText("输入搜索内容（支持正则表达式）...");
    m_searchInput->setMinimumWidth(300);

    toolbarLayout->addWidget(m_openButton);
    toolbarLayout->addWidget(m_searchInput);
    toolbarLayout->addWidget(m_searchButton);
    toolbarLayout->addWidget(m_cancelButton);
    toolbarLayout->addWidget(m_removePatternButton);
    toolbarLayout->addWidget(m_clearButton);
    toolbarLayout->addStretch();

    // 状态栏
    QHBoxLayout* statusLayout = new QHBoxLayout();
    m_patternsLabel = new QLabel("当前模式: 无", this);
    m_statusLabel = new QLabel("就绪", this);
    m_progressBar = new QProgressBar(this);
    m_progressBar->setVisible(false);
    m_progressBar->setMaximumWidth(200);

    statusLayout->addWidget(m_patternsLabel);
    statusLayout->addStretch();
    statusLayout->addWidget(m_statusLabel);
    statusLayout->addWidget(m_progressBar);

    // 主内容区域
    QHBoxLayout* contentLayout = new QHBoxLayout();

    // 日志显示区域
    m_textEdit = new QPlainTextEdit(this);
    m_textEdit->setReadOnly(true);

    QFont font("Courier New", 10);
    font.setFixedPitch(true);
    m_textEdit->setFont(font);
    m_textEdit->setLineWrapMode(QPlainTextEdit::NoWrap);

    // 搜索结果列表
    QGroupBox* resultsGroup = new QGroupBox("搜索结果 (按行号排序)", this);
    QVBoxLayout* resultsLayout = new QVBoxLayout(resultsGroup);

    m_searchResultsList = new QListWidget(this);
    m_searchResultsList->setMaximumWidth(450);
    m_searchResultsList->setMinimumWidth(350);

    m_resultStatsLabel = new QLabel("总计: 0 个结果", this);
    m_resultStatsLabel->setWordWrap(true);

    resultsLayout->addWidget(m_resultStatsLabel);
    resultsLayout->addWidget(m_searchResultsList);

    contentLayout->addWidget(m_textEdit, 3);
    contentLayout->addWidget(resultsGroup, 1);

    mainLayout->addLayout(toolbarLayout);
    mainLayout->addLayout(statusLayout);
    mainLayout->addLayout(contentLayout);

    // 连接信号槽
    connect(m_openButton, &QPushButton::clicked, this, &LogViewer::onOpenFile);
    connect(m_searchButton, &QPushButton::clicked, this, &LogViewer::onSearch);
    connect(m_cancelButton, &QPushButton::clicked, this, &LogViewer::onCancelSearch);
    connect(m_clearButton, &QPushButton::clicked, this, &LogViewer::onClearHighlights);
    connect(m_removePatternButton, &QPushButton::clicked, this, &LogViewer::onRemovePattern);
    connect(m_searchResultsList, &QListWidget::itemClicked,
            this, &LogViewer::onSearchItemClicked);
    connect(m_searchInput, &QLineEdit::returnPressed, this, &LogViewer::onSearch);

    // 滚动时预加载内容
    connect(m_textEdit->verticalScrollBar(), &QScrollBar::valueChanged,
            this, &LogViewer::onVisibleLinesChanged);

    // 设置上下文菜单
    m_searchResultsList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_searchResultsList, &QListWidget::customContextMenuRequested,
            [this](const QPoint& pos) {
                QMenu menu;
                QAction* removeAction = menu.addAction("移除此模式");
                connect(removeAction, &QAction::triggered, this, &LogViewer::onRemovePattern);
                menu.exec(m_searchResultsList->mapToGlobal(pos));
            });
}

void LogViewer::onOpenFile()
{
    QString fileName = QFileDialog::getOpenFileName(this,
        "打开日志文件", "", "文本文件 (*.txt);;日志文件 (*.log);;所有文件 (*)");

    if (!fileName.isEmpty()) {
        loadFile(fileName);
    }
}

void LogViewer::loadFile(const QString& fileName)
{
    m_perfTimer.start();

    // 取消正在进行的搜索
    m_cancelSearch.store(1);
    if (m_currentSearch.isRunning()) {
        m_currentSearch.waitForFinished();
    }
    m_cancelSearch.store(0);

    // 关闭之前的文件
    if (m_mappedData) {
        m_file.unmap(m_mappedData);
        m_mappedData = nullptr;
    }
    if (m_file.isOpen()) {
        m_file.close();
    }

    // 打开新文件
    m_file.setFileName(fileName);
    if (!m_file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, "错误", "无法打开文件: " + m_file.errorString());
        return;
    }

    m_fileSize = m_file.size();
    m_currentFile = fileName;

    // 内存映射文件
    m_mappedData = m_file.map(0, m_fileSize);
    if (!m_mappedData) {
        QMessageBox::warning(this, "错误", "无法映射文件到内存");
        m_file.close();
        return;
    }

    // 快速建立行索引
    if (m_statusLabel) {
        m_statusLabel->setText("正在建立行索引...");
    }
    QCoreApplication::processEvents();

    m_lineOffsets.clear();
    m_lineOffsets.reserve(qMax(1000, static_cast<int>(m_fileSize / 80)));

    m_lineOffsets.append(0);

    const char* data = reinterpret_cast<const char*>(m_mappedData);
    for (qint64 i = 0; i < m_fileSize; ++i) {
        if (data[i] == '\n') {
            m_lineOffsets.append(i + 1);
        }
    }

    // 清除之前的搜索结果
    m_allSearchResults.clear();
    m_activePatterns.clear();
    m_patternColors.clear();
    m_lineCache.clear();

    // 清空编辑器
    if (m_textEdit) {
        m_textEdit->clear();
    }

    // 显示文件信息
    QString fileSizeStr;
    if (m_fileSize < 1024) {
        fileSizeStr = QString("%1 B").arg(m_fileSize);
    } else if (m_fileSize < 1024 * 1024) {
        fileSizeStr = QString("%1 KB").arg(m_fileSize / 1024.0, 0, 'f', 2);
    } else {
        fileSizeStr = QString("%1 MB").arg(m_fileSize / (1024.0 * 1024.0), 0, 'f', 2);
    }

    setWindowTitle(QString("Log Viewer - %1 (共 %2 行, %3)")
        .arg(QFileInfo(fileName).fileName())
        .arg(m_lineOffsets.size())
        .arg(fileSizeStr));

    if (m_statusLabel) {
        m_statusLabel->setText(QString("已加载 %1 行, 用时 %2 毫秒")
            .arg(m_lineOffsets.size())
            .arg(m_perfTimer.elapsed()));
    }

    // 更新UI
    updateSearchResultsList();
    updateResultStats();

    // 预加载第一屏内容
    loadVisibleLines();
}

int LogViewer::getFirstVisibleLine()
{
    if (!m_textEdit) return 0;
    QTextCursor cursor = m_textEdit->cursorForPosition(QPoint(0, 0));
    return cursor.blockNumber();
}

int LogViewer::getVisibleLineCount()
{
    if (!m_textEdit) return 0;
    QFontMetrics fm(m_textEdit->font());
    int lineHeight = fm.height();
    int viewportHeight = m_textEdit->viewport()->height();
    return viewportHeight / lineHeight;
}

void LogViewer::loadVisibleLines()
{
    if (m_lineOffsets.isEmpty() || !m_textEdit) return;

    int firstLine = getFirstVisibleLine();
    int visibleCount = getVisibleLineCount();

    int startLine = qMax(0, firstLine - 100);
    int endLine = qMin(m_lineOffsets.size() - 1, firstLine + visibleCount + 100);

    m_textEdit->clear();

    for (int i = startLine; i <= endLine; ++i) {
        QString line = getLine(i);
        if (!line.isEmpty()) {
            m_textEdit->appendPlainText(line);
        }
    }

    QTextCursor cursor(m_textEdit->document());
    cursor.movePosition(QTextCursor::NextBlock, QTextCursor::MoveAnchor,
                        qMax(0, firstLine - startLine));
    m_textEdit->setTextCursor(cursor);

    // 应用所有高亮
    applyAllHighlights();
}

void LogViewer::onVisibleLinesChanged()
{
    if (m_lineOffsets.isEmpty() || !m_textEdit) return;

    int firstLine = getFirstVisibleLine();
    int visibleCount = getVisibleLineCount();

    int startLine = qMax(0, firstLine - 200);
    int endLine = qMin(m_lineOffsets.size() - 1, firstLine + visibleCount + 200);

    preloadLineCache(startLine, endLine);

    if (firstLine < 100 || firstLine > m_lineOffsets.size() - visibleCount - 100) {
        loadVisibleLines();
    }
}

QString LogViewer::getLine(int lineNumber)
{
    if (lineNumber < 0 || lineNumber >= m_lineOffsets.size() || !m_mappedData) {
        return QString();
    }

    QMutexLocker locker(&m_cacheMutex);
    if (LineCache* cached = m_lineCache.object(lineNumber)) {
        return cached->content;
    }

    qint64 start = m_lineOffsets[lineNumber];
    qint64 end = (lineNumber + 1 < m_lineOffsets.size())
                 ? m_lineOffsets[lineNumber + 1] - 1
                 : m_fileSize;

    if (end > start && start >= 0 && end <= m_fileSize) {
        qint64 length = end - start;
        if (length > 0 && length < 100000) {
            QByteArray lineData;
            lineData.reserve(static_cast<int>(length));

            const char* data = reinterpret_cast<const char*>(m_mappedData + start);
            lineData.append(data, static_cast<int>(length));

            QString line = QString::fromUtf8(lineData);
            if (line.isEmpty() && !lineData.isEmpty()) {
                line = QString::fromLatin1(lineData);
            }
            line = line.trimmed();

            LineCache* cache = new LineCache;
            cache->content = line;
            cache->offset = start;
            cache->length = static_cast<int>(length);
            m_lineCache.insert(lineNumber, cache);

            return line;
        }
    }

    return QString();
}

void LogViewer::preloadLineCache(int startLine, int endLine)
{
    QtConcurrent::run([this, startLine, endLine]() {
        for (int i = startLine; i <= endLine && i < m_lineOffsets.size(); ++i) {
            getLine(i);
        }
    });
}

QColor LogViewer::generateColorForPattern(const QString& pattern)
{
    if (m_patternColors.contains(pattern)) {
        return m_patternColors[pattern];
    }

    static const QList<QColor> presetColors = {
        QColor(255, 200, 200, 160),  // 浅红
        QColor(200, 255, 200, 160),  // 浅绿
        QColor(200, 200, 255, 160),  // 浅蓝
        QColor(255, 255, 200, 160),  // 浅黄
        QColor(255, 200, 255, 160),  // 浅紫
        QColor(200, 255, 255, 160),  // 浅青
        QColor(255, 220, 180, 160),  // 浅橙
        QColor(220, 220, 255, 160),  // 淡紫蓝
    };

    static int colorIndex = 0;
    QColor newColor = presetColors[colorIndex % presetColors.size()];
    colorIndex++;

    m_patternColors[pattern] = newColor;
    return newColor;
}

void LogViewer::safeUpdateProgress(int current, int total)
{
    // 使用信号槽方式安全更新UI
    emit onSearchProgress(current, total);
}

void LogViewer::onSearch()
{
    if (m_lineOffsets.isEmpty()) {
        QMessageBox::information(this, "提示", "请先打开一个日志文件");
        return;
    }

    if (m_currentSearch.isRunning()) {
        onCancelSearch();
        return;
    }

    QString pattern = m_searchInput->text().trimmed();
    if (pattern.isEmpty()) {
        QMessageBox::warning(this, "警告", "请输入搜索内容");
        return;
    }

    // 检查是否已经搜索过这个模式
    bool patternExists = m_activePatterns.contains(pattern);
    if (patternExists) {
        int result = QMessageBox::question(this, "重复模式",
            "已经搜索过这个模式，是否重新搜索？\n"
            "选择'是'将重新搜索并更新结果\n"
            "选择'否'将保留现有结果",
            QMessageBox::Yes | QMessageBox::No);

        if (result == QMessageBox::No) {
            return;
        }
        // 如果选择是，先移除旧模式的结果
        removePattern(pattern);
    }

    // 搜索选项对话框
    QDialog dialog(this);
    dialog.setWindowTitle("搜索选项");
    QVBoxLayout* layout = new QVBoxLayout(&dialog);

    QCheckBox* regexCheckBox = new QCheckBox("使用正则表达式", &dialog);
    QCheckBox* caseSensitiveCheckBox = new QCheckBox("区分大小写", &dialog);
    QCheckBox* parallelCheckBox = new QCheckBox("并行搜索（更快）", &dialog);
    parallelCheckBox->setChecked(true);

    layout->addWidget(new QLabel("搜索模式: " + pattern));
    layout->addWidget(regexCheckBox);
    layout->addWidget(caseSensitiveCheckBox);
    layout->addWidget(parallelCheckBox);

    QLabel* infoLabel = new QLabel(QString("文件大小: %1 MB, 行数: %2")
        .arg(m_fileSize / (1024.0 * 1024.0), 0, 'f', 2)
        .arg(m_lineOffsets.size()));
    layout->addWidget(infoLabel);

    QDialogButtonBox* buttonBox = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, Qt::Horizontal, &dialog);
    layout->addWidget(buttonBox);

    connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    bool useRegex = regexCheckBox->isChecked();
    bool caseSensitive = caseSensitiveCheckBox->isChecked();
    bool useParallel = parallelCheckBox->isChecked();

    // 为新模式生成颜色
    generateColorForPattern(pattern);

    m_cancelSearch.store(0);

    if (m_searchButton) m_searchButton->setEnabled(false);
    if (m_cancelButton) m_cancelButton->setEnabled(true);
    if (m_progressBar) {
        m_progressBar->setVisible(true);
        m_progressBar->setValue(0);
    }
    if (m_statusLabel) m_statusLabel->setText("正在搜索...");

    m_perfTimer.start();

    // 创建进度回调
    std::function<void(int,int)> progressCallback = [this](int current, int total) {
        emit onSearchProgress(current, total);
    };

    // 启动搜索
    if (useParallel) {
        m_currentSearch = QtConcurrent::run([this, pattern, useRegex, caseSensitive, progressCallback]() {
            return parallelSearch(pattern, useRegex, caseSensitive, m_cancelSearch, progressCallback);
        });
    } else {
        m_currentSearch = QtConcurrent::run([this, pattern, useRegex, caseSensitive, progressCallback]() {
            return fastSearch(pattern, useRegex, caseSensitive, m_cancelSearch, progressCallback);
        });
    }

    // 监控搜索进度
    QTimer* progressTimer = new QTimer(this);
    connect(progressTimer, &QTimer::timeout, [this, progressTimer]() {
        if (m_currentSearch.isFinished()) {
            progressTimer->stop();
            progressTimer->deleteLater();
            onSearchFinished();
        }
    });
    progressTimer->start(100);
}

QList<SearchResult> LogViewer::fastSearch(const QString& pattern, bool useRegex,
                                           bool caseSensitive, QAtomicInt& cancelFlag,
                                           std::function<void(int,int)> progressCallback)
{
    QList<SearchResult> results;
    int totalLines = m_lineOffsets.size();

    QRegularExpression regex;
    Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

    if (useRegex) {
        regex.setPattern(pattern);
        regex.setPatternOptions(caseSensitive ? QRegularExpression::NoPatternOption
                                              : QRegularExpression::CaseInsensitiveOption);
        if (!regex.isValid()) {
            return results;
        }
    }

    for (int i = 0; i < totalLines && !cancelFlag.load(); ++i) {
        if (i % 1000 == 0) {
            if (progressCallback) {
                progressCallback(i, totalLines);
            }
        }

        QString content = getLine(i);
        if (content.isEmpty()) continue;

        bool match = false;
        if (useRegex) {
            match = regex.match(content).hasMatch();
        } else {
            match = content.contains(pattern, cs);
        }

        if (match) {
            SearchResult result;
            result.lineNumber = i;
            result.fileOffset = m_lineOffsets[i];
            result.color = m_patternColors[pattern];
            result.pattern = pattern;
            results.append(result);
        }
    }

    return results;
}

QList<SearchResult> LogViewer::parallelSearch(const QString& pattern, bool useRegex,
                                               bool caseSensitive, QAtomicInt& cancelFlag,
                                               std::function<void(int,int)> progressCallback)
{
    QList<SearchResult> results;
    int totalLines = m_lineOffsets.size();
    int batchSize = BATCH_SIZE;
    int numBatches = (totalLines + batchSize - 1) / batchSize;

    QRegularExpression regex;
    Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

    if (useRegex) {
        regex.setPattern(pattern);
        regex.setPatternOptions(caseSensitive ? QRegularExpression::NoPatternOption
                                              : QRegularExpression::CaseInsensitiveOption);
        if (!regex.isValid()) {
            return results;
        }
    }

    QList<QFuture<QList<SearchResult>>> futures;

    for (int batch = 0; batch < numBatches; ++batch) {
        if (cancelFlag.load()) break;

        int startLine = batch * batchSize;
        int endLine = qMin(startLine + batchSize, totalLines);

        QFuture<QList<SearchResult>> future = QtConcurrent::run([&, startLine, endLine]() {
            QList<SearchResult> batchResults;
            for (int line = startLine; line < endLine && !cancelFlag.load(); ++line) {
                QString content = getLine(line);
                if (content.isEmpty()) continue;

                bool match = false;
                if (useRegex) {
                    match = regex.match(content).hasMatch();
                } else {
                    match = content.contains(pattern, cs);
                }

                if (match) {
                    SearchResult result;
                    result.lineNumber = line;
                    result.fileOffset = m_lineOffsets[line];
                    result.color = m_patternColors[pattern];
                    result.pattern = pattern;
                    batchResults.append(result);
                }
            }
            return batchResults;
        });

        futures.append(future);
    }

    for (int i = 0; i < futures.size() && !cancelFlag.load(); ++i) {
        results.append(futures[i].result());
        if (progressCallback) {
            progressCallback(i + 1, futures.size());
        }
    }

    return results;
}

void LogViewer::onSearchProgress(int current, int total)
{
    // 检查是否在主线程中 - Qt5的正确方式
    if (QThread::currentThread() != qApp->thread()) {
        // 如果不是主线程，通过信号槽转到主线程
        QMetaObject::invokeMethod(this, "onSearchProgress",
                                  Qt::QueuedConnection,
                                  Q_ARG(int, current),
                                  Q_ARG(int, total));
        return;
    }

    // 安全地更新UI
    QMutexLocker locker(&m_uiMutex);
    if (m_progressBar) {
        m_progressBar->setMaximum(total);
        m_progressBar->setValue(current);
    }
}

void LogViewer::onSearchFinished()
{
    if (!m_currentSearch.isFinished()) {
        return;
    }

    QList<SearchResult> newResults = m_currentSearch.result();
    QString pattern = m_searchInput->text().trimmed();

    if (m_cancelSearch.load()) {
        if (m_statusLabel) m_statusLabel->setText("搜索已取消");
    } else {
        // 处理新结果 - 合并并排序
        mergeAndSortResults(newResults, pattern);
    }

    if (m_searchButton) m_searchButton->setEnabled(true);
    if (m_cancelButton) m_cancelButton->setEnabled(false);
    if (m_progressBar) m_progressBar->setVisible(false);
}

void LogViewer::mergeAndSortResults(const QList<SearchResult>& newResults, const QString& pattern)
{
    if (newResults.isEmpty()) {
        QMessageBox::information(this, "搜索结果", "没有找到匹配的内容");
        return;
    }

    m_activePatterns.insert(pattern);

    // 将新结果添加到总结果列表中
    m_allSearchResults.append(newResults);

    // 按行号排序所有结果
    std::sort(m_allSearchResults.begin(), m_allSearchResults.end(),
              [](const SearchResult& a, const SearchResult& b) {
                  return a.lineNumber < b.lineNumber;
              });

    // 更新UI
    updateSearchResultsList();
    applyAllHighlights();
    updateResultStats();

    // 更新模式显示
    QString patternsText = "当前模式: ";
    QStringList patternList = m_activePatterns.values();
    for (int i = 0; i < patternList.size(); ++i) {
        if (i > 0) patternsText += " | ";
        patternsText += QString("<font color='%1'>%2</font>")
            .arg(m_patternColors[patternList[i]].name())
            .arg(patternList[i]);
    }
    if (m_patternsLabel) {
        m_patternsLabel->setText(patternsText);
    }

    if (m_statusLabel) {
        m_statusLabel->setText(QString("搜索完成，找到 %1 个新结果，总计 %2 个结果，用时 %3 毫秒")
            .arg(newResults.size())
            .arg(m_allSearchResults.size())
            .arg(m_perfTimer.elapsed()));
    }
}

void LogViewer::updateSearchResultsList()
{
    if (!m_searchResultsList) return;

    m_searchResultsList->clear();

    int lastLine = -1;
    for (const auto& result : m_allSearchResults) {
        // 如果是新行的第一个结果，添加行标记
        QString prefix = (result.lineNumber != lastLine) ? "▶ " : "  ";

        QString displayText = QString("%1行 %2 [%3]")
            .arg(prefix)
            .arg(result.lineNumber + 1, 6)
            .arg(result.pattern);

        QListWidgetItem* item = new QListWidgetItem(displayText);
        item->setData(Qt::UserRole, result.lineNumber);
        item->setData(Qt::UserRole + 1, result.pattern);
        item->setBackground(result.color);

        // 如果是同一行的多个结果，使用斜体显示
        if (prefix == "  ") {
            QFont font = item->font();
            font.setItalic(true);
            item->setFont(font);
        }

        m_searchResultsList->addItem(item);
        lastLine = result.lineNumber;
    }
}

void LogViewer::updateResultStats()
{
    if (!m_resultStatsLabel) return;

    QMap<QString, int> patternCount;
    for (const auto& result : m_allSearchResults) {
        patternCount[result.pattern]++;
    }

    QString stats = QString("总计: %1 个结果 (按行号排序)").arg(m_allSearchResults.size());
    if (!patternCount.isEmpty()) {
        stats += "\n\n按模式统计:";
        for (auto it = patternCount.begin(); it != patternCount.end(); ++it) {
            stats += QString("\n  • %1: %2 个结果")
                .arg(it.key())
                .arg(it.value());
        }
    }

    m_resultStatsLabel->setText(stats);
}

void LogViewer::applyAllHighlights()
{
    if (m_allSearchResults.isEmpty() || m_lineOffsets.isEmpty() || !m_textEdit) {
        return;
    }

    // 获取当前可见区域
    int firstLine = getFirstVisibleLine();
    int visibleCount = getVisibleLineCount();
    int startLine = qMax(0, firstLine - 100);
    int endLine = qMin(m_lineOffsets.size() - 1, firstLine + visibleCount + 100);

    QTextCursor docCursor(m_textEdit->document());
    docCursor.beginEditBlock();

    // 先清除所有格式
    docCursor.select(QTextCursor::Document);
    QTextCharFormat clearFormat;
    clearFormat.setBackground(Qt::white);
    docCursor.mergeCharFormat(clearFormat);

    // 为可见区域的每一行应用高亮
    for (int line = startLine; line <= endLine; ++line) {
        // 找出该行的所有结果
        QList<SearchResult> lineResults;
        for (const auto& result : m_allSearchResults) {
            if (result.lineNumber == line) {
                lineResults.append(result);
            }
        }

        if (!lineResults.isEmpty()) {
            // 计算在文档中的行号
            int docLine = line - startLine;
            if (docLine >= 0 && docLine < m_textEdit->document()->blockCount()) {
                QTextBlock block = m_textEdit->document()->findBlockByNumber(docLine);
                if (block.isValid()) {
                    docCursor.setPosition(block.position());
                    docCursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);

                    QTextCharFormat format;

                    // 混合多个结果的颜色
                    if (lineResults.size() > 1) {
                        int r = 0, g = 0, b = 0, a = 0;
                        for (const auto& result : lineResults) {
                            r += result.color.red();
                            g += result.color.green();
                            b += result.color.blue();
                            a += result.color.alpha();
                        }
                        r /= lineResults.size();
                        g /= lineResults.size();
                        b /= lineResults.size();
                        a /= lineResults.size();

                        format.setBackground(QColor(r, g, b, a));
                    } else {
                        format.setBackground(lineResults.first().color);
                    }

                    docCursor.mergeCharFormat(format);
                }
            }
        }
    }

    docCursor.endEditBlock();
}

void LogViewer::clearCurrentHighlights()
{
    if (!m_textEdit) return;

    QTextCursor cursor(m_textEdit->document());
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    QTextCharFormat format;
    format.setBackground(Qt::white);
    cursor.mergeCharFormat(format);
    cursor.endEditBlock();
}

void LogViewer::onSearchItemClicked(QListWidgetItem* item)
{
    if (!item) return;

    int lineNumber = item->data(Qt::UserRole).toInt();
    scrollToLine(lineNumber);
}

void LogViewer::scrollToLine(int lineNumber)
{
    if (lineNumber < 0 || lineNumber >= m_lineOffsets.size() || !m_textEdit) return;

    QString line = getLine(lineNumber);

    int firstLine = getFirstVisibleLine();
    int startLine = qMax(0, firstLine - 100);
    int docLine = lineNumber - startLine;

    if (docLine >= 0 && docLine < m_textEdit->document()->blockCount()) {
        QTextCursor cursor(m_textEdit->document());
        cursor.movePosition(QTextCursor::NextBlock, QTextCursor::MoveAnchor, docLine);
        m_textEdit->setTextCursor(cursor);
        m_textEdit->ensureCursorVisible();

        // 临时高亮
        cursor.movePosition(QTextCursor::StartOfBlock);
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);

        QTextCharFormat format;
        format.setBackground(Qt::cyan);
        cursor.mergeCharFormat(format);

        QTimer::singleShot(500, [this]() {
            applyAllHighlights();
        });
    } else {
        loadVisibleLines();
        QTimer::singleShot(100, [this, lineNumber]() {
            scrollToLine(lineNumber);
        });
    }

    if (m_statusLabel) {
        m_statusLabel->setText(QString("跳转到行 %1: %2")
            .arg(lineNumber + 1)
            .arg(line.left(100)));
    }
}

void LogViewer::onClearHighlights()
{
    if (m_allSearchResults.isEmpty()) return;

    int result = QMessageBox::question(this, "确认清除",
        "确定要清除所有搜索结果吗？",
        QMessageBox::Yes | QMessageBox::No);

    if (result == QMessageBox::Yes) {
        m_allSearchResults.clear();
        m_activePatterns.clear();

        if (m_searchResultsList) m_searchResultsList->clear();
        if (m_resultStatsLabel) m_resultStatsLabel->setText("总计: 0 个结果");
        if (m_patternsLabel) m_patternsLabel->setText("当前模式: 无");

        clearCurrentHighlights();
        if (m_statusLabel) m_statusLabel->setText("已清除所有高亮");
    }
}

void LogViewer::onRemovePattern()
{
    if (m_activePatterns.isEmpty()) {
        QMessageBox::information(this, "提示", "没有可移除的搜索模式");
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle("选择要移除的模式");
    QVBoxLayout* layout = new QVBoxLayout(&dialog);

    QListWidget* patternList = new QListWidget(&dialog);
    for (const auto& pattern : m_activePatterns) {
        QListWidgetItem* item = new QListWidgetItem(pattern);
        item->setBackground(m_patternColors[pattern]);
        patternList->addItem(item);
    }

    layout->addWidget(new QLabel("请选择要移除的搜索模式:"));
    layout->addWidget(patternList);

    QDialogButtonBox* buttonBox = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, Qt::Horizontal, &dialog);
    layout->addWidget(buttonBox);

    connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() == QDialog::Accepted && patternList->currentItem()) {
        QString patternToRemove = patternList->currentItem()->text();
        removePattern(patternToRemove);
    }
}

void LogViewer::removePattern(const QString& pattern)
{
    // 过滤掉要移除的模式的结果
    QList<SearchResult> newResults;
    for (const auto& result : m_allSearchResults) {
        if (result.pattern != pattern) {
            newResults.append(result);
        }
    }
    m_allSearchResults = newResults;

    // 从活跃模式中移除
    m_activePatterns.remove(pattern);

    // 更新UI
    updateSearchResultsList();
    applyAllHighlights();
    updateResultStats();

    // 更新模式显示
    QString patternsText = "当前模式: ";
    QStringList patternList = m_activePatterns.values();
    for (int i = 0; i < patternList.size(); ++i) {
        if (i > 0) patternsText += " | ";
        patternsText += QString("<font color='%1'>%2</font>")
            .arg(m_patternColors[patternList[i]].name())
            .arg(patternList[i]);
    }
    if (m_activePatterns.isEmpty()) {
        patternsText = "当前模式: 无";
    }
    if (m_patternsLabel) {
        m_patternsLabel->setText(patternsText);
    }

    if (m_statusLabel) {
        m_statusLabel->setText(QString("已移除模式 '%1'，剩余 %2 个结果")
            .arg(pattern)
            .arg(m_allSearchResults.size()));
    }
}

void LogViewer::onCancelSearch()
{
    m_cancelSearch.store(1);
    if (m_statusLabel) {
        m_statusLabel->setText("正在取消搜索...");
    }
}