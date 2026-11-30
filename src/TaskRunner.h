// Una tarea larga cada vez en un hilo secundario. El trabajo devuelve lo que hay que hacer despues en el hilo de la
// interfaz (publicar resultados), de modo que la interfaz no comparte datos a medias con el hilo
#pragma once

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <string>
#include <thread>

#include "TaskProgress.h"

class TaskRunner
{
public:
    using Done = std::function<void()>;
    using Work = std::function<Done(TaskProgress&)>;
    using Failure = std::function<void(const std::string&)>;

    ~TaskRunner()
    {
        progress_.cancel();
        if (thread_.joinable()) thread_.join();
    }

    // false si ya hay una tarea en marcha. `onError` recibe el motivo si el trabajo lanza una excepcion
    bool start(const std::string& title, Work work, Failure onError)
    {
        if (running_) return false;
        progress_.reset();
        title_ = title;
        done_ = nullptr;
        finished_ = false;
        running_ = true;
        started_ = std::chrono::steady_clock::now();
        thread_ = std::thread([this, work = std::move(work), onError = std::move(onError)]() {
            try
            {
                done_ = work(progress_);
            }
            catch (const std::exception& e)
            {
                const std::string reason = e.what();
                done_ = [onError, reason]() { if (onError) onError(reason); };
            }
            finished_ = true;
        });
        return true;
    }

    // Desde el hilo de la interfaz, una vez por fotograma: si la tarea ha terminado ejecuta su continuacion
    void poll()
    {
        if (!running_ || !finished_) return;
        thread_.join();
        running_ = false;
        const Done done = std::move(done_);
        done_ = nullptr;
        if (done) done();
    }

    bool busy() const { return running_; }
    void cancel() { if (running_) progress_.cancel(); }
    bool cancelling() const { return running_ && progress_.cancelled(); }
    const TaskProgress& progress() const { return progress_; }
    const std::string& title() const { return title_; }
    int seconds() const
    {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_).count());
    }

private:
    std::thread thread_;
    std::atomic<bool> finished_{ false };
    bool running_ = false;  // solo lo toca el hilo de la interfaz
    Done done_;
    TaskProgress progress_;
    std::string title_;
    std::chrono::steady_clock::time_point started_;
};
