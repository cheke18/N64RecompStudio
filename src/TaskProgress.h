// Avance y cancelacion de una tarea larga: el hilo de trabajo escribe y la interfaz lee
#pragma once

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>

class TaskProgress
{
public:
    void reset()
    {
        cancel_ = false;
        std::lock_guard<std::mutex> lock(mutex_);
        base_ = 0.0f;
        scale_ = 1.0f;
        from_ = to_ = value_ = 0.0f;
        text_.clear();
    }

    void cancel() { cancel_ = true; }
    bool cancelled() const { return cancel_.load(); }

    // Parte de la barra que ocupa lo que viene despues (p. ej. el analisis detras de aplicar parches)
    void range(float base, float end)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        base_ = base;
        scale_ = end - base;
    }

    // Paso actual, que mueve la barra entre `from` y `to` (0..1 dentro del rango)
    void step(const std::string& text, float from, float to)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        text_ = text;
        from_ = base_ + from * scale_;
        to_ = base_ + to * scale_;
        value_ = (std::max)(value_, from_);
    }

    // Avance dentro del paso actual (0..1). La barra nunca retrocede
    void advance(double fraction)
    {
        const float part = static_cast<float>((std::min)((std::max)(fraction, 0.0), 1.0));
        std::lock_guard<std::mutex> lock(mutex_);
        value_ = (std::max)(value_, from_ + (to_ - from_) * part);
    }

    // Cambia solo el texto del paso
    void describe(const std::string& text)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        text_ = text;
    }

    float fraction() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return value_;
    }

    std::string text() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return text_;
    }

private:
    std::atomic<bool> cancel_{ false };
    mutable std::mutex mutex_;
    float base_ = 0.0f, scale_ = 1.0f, from_ = 0.0f, to_ = 0.0f, value_ = 0.0f;
    std::string text_;
};

// Atajos para el codigo que admite trabajar sin seguimiento (puntero nulo)
inline bool taskCancelled(const TaskProgress* task) { return task && task->cancelled(); }
inline void taskStep(TaskProgress* task, const std::string& text, float from, float to) { if (task) task->step(text, from, to); }
inline void taskAdvance(TaskProgress* task, double fraction) { if (task) task->advance(fraction); }
