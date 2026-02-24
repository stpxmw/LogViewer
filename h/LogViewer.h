#ifndef LOGVIEWER_H
#define LOGVIEWER_H

#include <QMainWindow>
#include <QMap>
#include <QColor>
#include <QRegularExpression>
#include <QListWidgetItem>
#include <QLabel>
#include <QTimer>
#include <QSet>
#include <QElapsedTimer>
#include <QFuture>
#include <QAtomicInt>
#include <QCache>
#include <QMutex>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QLineEdit>
#include <QListWidget>
#include <QProgressBar>
#include <QFile>
#include <QTextStream>
#include <QScrollBar>
#include <QMenu>
#include <QAction>
#include <QCoreApplication>
#include <QPointer>

QT_BEGIN_NAMESPACE
class QGroupBox;
class QTextCharFormat;
QT_END_NAMESPACE

// 搜索结果结构
struct SearchResult {
    int lineNumber;
    qint64 fileOffset;
    QColor color;
    QString pattern;

    bool operator<(const SearchResult& other) const {
        return lineNumber < other.lineNumber;
    }
};

// 行缓存结构
struct LineCache {
    QString content;
    qint64 offset;
    int length;
};

class LogViewer : public QMainWindow
{
    Q_OBJECT

public:
    explicit LogViewer(QWidget *parent = nullptr);
    ~LogViewer();

private slots:
    void onOpenFile();
    void onSearch();
    void onSearchItemClicked(QListWidgetItem* item);
    void onClearHighlights();
    void onRemovePattern();
    void onCancelSearch();
    void onVisibleLinesChanged();
    void onSearchProgress(int current, int total);
    void onSearchFinished();

private:
    void setupUI();
    void loadFile(const QString& fileName);
    void processSearchResults(const QList<SearchResult>& newResults, const QString& pattern);
    void mergeAndSortResults(const QList<SearchResult>& newResults, const QString& pattern);
    void clearCurrentHighlights();
    void applyAllHighlights();
    void updateSearchResultsList();
    void updateResultStats();
    QColor generateColorForPattern(const QString& pattern);
    void scrollToLine(int lineNumber);
    void removePattern(const QString& pattern);
    QString getLine(int lineNumber);
    void preloadLineCache(int startLine, int endLine);
    void loadVisibleLines();
    int getFirstVisibleLine();
    int getVisibleLineCount();
    void safeUpdateProgress(int current, int total);

    // 优化的搜索函数
    QList<SearchResult> fastSearch(const QString& pattern, bool useRegex, bool caseSensitive,
                                    QAtomicInt& cancelFlag, std::function<void(int,int)> progressCallback);
    QList<SearchResult> parallelSearch(const QString& pattern, bool useRegex, bool caseSensitive,
                                        QAtomicInt& cancelFlag, std::function<void(int,int)> progressCallback);

    // UI 组件 - 使用 QPointer 进行安全访问
    QPointer<QPlainTextEdit> m_textEdit;
    QPointer<QPushButton> m_openButton;
    QPointer<QPushButton> m_searchButton;
    QPointer<QPushButton> m_cancelButton;
    QPointer<QPushButton> m_clearButton;
    QPointer<QPushButton> m_removePatternButton;
    QPointer<QLineEdit> m_searchInput;
    QPointer<QListWidget> m_searchResultsList;
    QPointer<QLabel> m_resultStatsLabel;
    QPointer<QLabel> m_patternsLabel;
    QPointer<QLabel> m_statusLabel;
    QPointer<QProgressBar> m_progressBar;

    // 文件相关
    QString m_currentFile;
    QFile m_file;
    uchar* m_mappedData;
    qint64 m_fileSize;
    QList<qint64> m_lineOffsets;
    QAtomicInt m_cancelSearch;

    // 缓存
    QCache<int, LineCache> m_lineCache;
    QMutex m_cacheMutex;

    // 搜索结果 - 统一存储所有结果
    QList<SearchResult> m_allSearchResults;
    QMap<QString, QColor> m_patternColors;
    QSet<QString> m_activePatterns;

    // 性能优化
    QFuture<QList<SearchResult>> m_currentSearch;
    QElapsedTimer m_perfTimer;
    QMutex m_uiMutex;  // 用于保护UI操作的互斥锁

    static constexpr int CACHE_SIZE = 1000;
    static constexpr int BATCH_SIZE = 10000;
};

#endif // LOGVIEWER_H