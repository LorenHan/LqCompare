#include "vcsavailability.h"

#include <QDir>
#include <QObject>
#include <QMutexLocker>

namespace LqCompare {
namespace Vcs {

bool isVcsActionId(const QString &actionId)
{
    // 只认前缀 `VCS-`，不认裸的 `VCS`：规格条目号是「域-编号」两段式
    // （`tools/spec/` 的口径），裸 `VCS` 不是一个条目号。把裸前缀也算进来的话，
    // 将来某个域名为 `VCSX` 的条目号会被一起置灰——而那种错误只有在真加了
    // 那条规格之后才会显形。
    return actionId.startsWith(QLatin1String("VCS-"));
}

QString unavailableReason(const Error &error)
{
    if (error.code == ErrorCode::Unavailable) {
        return QObject::tr("未检测到 git：版本控制命令需要本机已安装 git，且能在 PATH 上执行。");
    }
    // 其余错误码照样置灰，但**不要**都说成「没有 git」：用户会去装一个已经装好的 git，
    // 而真正的原因（进程起不来、输出超限、路径非法）一个字都没被说出来。
    const QString detail = error.message.isEmpty() ? error.detail : error.message;
    if (detail.isEmpty())
        return QObject::tr("版本控制后端当前不可用。");
    return QObject::tr("版本控制后端当前不可用：%1").arg(detail);
}

CommandAvailability probeAvailability(const Backend *backend)
{
    if (!backend) {
        // 没有后端与「后端说没有 git」是两件事，但对用户是同一件事：现在用不了。
        // 走同一个 `unavailableReason()`，于是两句文案只有一个出处。
        return {false, unavailableReason(Error{ErrorCode::Unavailable, {}, {}})};
    }
    const Error error = backend->availability();
    if (!error.isError())
        return {true, {}};
    return {false, unavailableReason(error)};
}

RepositoryCache::RepositoryCache(QSharedPointer<Backend> backend)
    : m_backend(std::move(backend))
{
}

RepositoryCache::~RepositoryCache() = default;

void RepositoryCache::setBackend(QSharedPointer<Backend> backend)
{
    QMutexLocker lock(&m_mutex);
    m_backend = std::move(backend);
    m_entries.clear();
    // 旧后端所有在途探测的票号失效，不得向新后端的缓存写入。
    m_pendingProbes.clear();
    ++m_generation;
}

QString RepositoryCache::keyFor(const QString &path) const
{
    if (path.isEmpty())
        return {};
    // 相对路径先按当前工作目录绝对化：同一条相对路径只有在同一个工作目录下才指同一处，
    // 而缓存跨调用存在，工作目录却可能已经变了（尤其是被别的模块 chdir 过的宿主进程）。
    const QString absolute = QDir::isAbsolutePath(path) ? path : QDir::current().absoluteFilePath(path);
    return QDir::cleanPath(absolute);
}

Result<Repository> RepositoryCache::detect(const QString &path, const std::atomic_bool *cancel)
{
    const QString key = keyFor(path);
    if (key.isEmpty()) {
        // 空路径不是「没缓存」而是「问错了」，直接报错且不进缓存：
        // 把它缓存成一条 NotRepository 会让「空路径」这个调用方的 bug 从此隐身。
        return {{}, {ErrorCode::InvalidPath, QObject::tr("未指定路径，无法探测 Git 仓库。"), {}}};
    }

    // 在同一个锁内完成命中判定、捕获后端和分配路径票号。否则失效可能
    // 插在「未命中」和「取得代次」之间，使旧查询误领新票号。
    quint64 probe = 0;
    QSharedPointer<Backend> backend;
    {
        QMutexLocker lock(&m_mutex);
        const auto it = m_entries.constFind(key);
        if (it != m_entries.constEnd()) {
            // 命中也要把错误码一起还回去：负结论（NotRepository）同样是缓存内容。
            if (it->error.isError())
                return {{}, it->error};
            return {it->repository, {}};
        }
        backend = m_backend;
        if (backend) {
            probe = ++m_generation;
            m_pendingProbes.insert(key, probe);
        }
    }

    // 锁外探测：最长可以走到 git 进程超时（默认 15 秒）。持锁跑它会把任何一个
    // 同线程或别的线程上的 clear()/invalidate() 一起卡住，而那两个入口的调用方
    // 大概率是界面。
    if (!backend)
        return {{}, {ErrorCode::Unavailable, {}, {}}};

    const auto probed = backend->detectRepo(key, cancel);
    const bool conclusive = probed.ok() || probed.error.code == ErrorCode::NotRepository;
    {
        QMutexLocker lock(&m_mutex);
        ++m_probes;
        const auto pending = m_pendingProbes.find(key);
        // 仅该路径最近启动、尚未失效的探测可留下缓存。刷新后晚返回的 HEAD /
        // NotRepository 不能覆盖新结论；新探测的瞬时失败也不能让旧结论复活。
        // 探测结束就移除票号，不为从未缓存或已经失效的路径无限积累状态。
        if (pending != m_pendingProbes.end() && pending.value() == probe) {
            m_pendingProbes.erase(pending);
            if (conclusive)
                m_entries.insert(key, Entry{probed.value, probed.error});
        }
    }
    return probed;
}

void RepositoryCache::invalidate(const QString &path)
{
    const QString key = keyFor(path);
    if (key.isEmpty())
        return;
    QMutexLocker lock(&m_mutex);
    m_entries.remove(key);
    m_pendingProbes.remove(key);
}

void RepositoryCache::clear()
{
    QMutexLocker lock(&m_mutex);
    m_entries.clear();
    m_pendingProbes.clear();
    ++m_generation;
}

int RepositoryCache::cachedPathCount() const
{
    QMutexLocker lock(&m_mutex);
    return m_entries.size();
}

int RepositoryCache::probeCount() const
{
    QMutexLocker lock(&m_mutex);
    return m_probes;
}

} // namespace Vcs
} // namespace LqCompare
