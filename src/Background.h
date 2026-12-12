#pragma once

#include <QFutureWatcher>
#include <QObject>
#include <QtConcurrentRun>

#include <type_traits>
#include <utility>

// Runs work on Qt's thread pool, then done with its result back on context's thread. Call it from context's thread.
// Nothing is called when context is destroyed first. For unpacking archives and other slow file work that would
// otherwise freeze the window.
template<typename Work, typename Done>
void runInBackground(QObject *context, Work work, Done done)
{
    using Result = std::invoke_result_t<Work>;
    auto watcher = new QFutureWatcher<Result>{context};
    QObject::connect(watcher, &QFutureWatcherBase::finished, context, [watcher, done = std::move(done)]() mutable {
        if constexpr (std::is_void_v<Result>)
            done();
        else
            done(watcher->result());
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run(std::move(work)));
}
