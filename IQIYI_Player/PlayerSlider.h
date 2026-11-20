#pragma once

#include <QSlider>
#include <QMouseEvent>

class PlayerSlider : public QSlider {
    Q_OBJECT
public:
    explicit PlayerSlider(QWidget* parent = nullptr) : QSlider(Qt::Horizontal, parent) {
        setMouseTracking(true);
        setFocusPolicy(Qt::NoFocus);
    }

signals:
    // 自定义信号：当用户通过点击或拖动改变进度时触发（通知解码器 Seek）
    void sigProgressSeek(int value);

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            // Qt 6 计算点击位置对应的数值：点击哪里，滑块直接跳到哪里！
            double posRatio = event->position().x() / (double)width();
            int targetValue = minimum() + (int)(posRatio * (maximum() - minimum()));

            setValue(targetValue);
            emit sigProgressSeek(targetValue); // 触发跳转
            event->accept();
        }
        QSlider::mousePressEvent(event);
    }
};