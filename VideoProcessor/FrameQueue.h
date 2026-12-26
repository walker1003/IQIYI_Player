#pragma once

#include <deque>                                                // 双端队列容器
#include <mutex>                                                // 互斥锁
#include <condition_variable>                                   // 条件变量

template <typename T>                                           // 通用帧节点模板 (兼容 VideoFrame 和 VideoAudioFrame)
struct FrameNode {
    T frame;                                                    // 帧数据对象
    int serial = 0;                                             // 所属播放序列号 (匹配 Seek 时间线)
    bool isEof = false;                                         // 是否为末尾结束哨兵帧
};

template <typename T>                                           // 线程安全的通用有界帧队列
class FrameQueue {
public:
    explicit FrameQueue(int maxFrames = 5)                      // 构造函数：设置队列最大帧数上限
        : m_maxFrames(maxFrames) {}

    ~FrameQueue() {                                             // 析构函数：中止并清理所有残留帧
        abort();
        flush();
    }

    void start() {                                              // 启动队列允许读写
        std::lock_guard<std::mutex> lock(m_mutex);
        m_abort = false;
    }

    void abort() {                                              // 中止队列并唤醒所有等待线程
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_abort = true;
        }
        m_condNotEmpty.notify_all();                            // 唤醒消费线程退出
        m_condNotFull.notify_all();                             // 唤醒生产线程退出
    }

    void flush() {                                              // 清空所有旧帧并递增序列号
        std::lock_guard<std::mutex> lock(m_mutex);
        m_queue.clear();
        m_serial++;                                             // 序列号 +1，作废解码线程手中正在转换的过期帧
        m_condNotFull.notify_all();                             // 唤醒因队列满而阻塞的解码线程
    }

    bool push(T&& frame, int serial, bool isEof = false) {      // 压入解码后的帧 (队列满时阻塞等待)
        std::unique_lock<std::mutex> lock(m_mutex);
        int entryQueueSerial = m_serial;                        // 记录等待前的序列号

        m_condNotFull.wait(lock, [&] {                          // 等待队列腾出空位，或发生中止/Seek
            return m_abort || m_serial != entryQueueSerial || (int)m_queue.size() < m_maxFrames;
            });

        if (m_abort || m_serial != entryQueueSerial) {          // 等待期间触发停止或 Seek，直接丢弃过期帧
            return false;
        }

        FrameNode<T> node;
        node.frame = std::move(frame);                          // 移动语义零拷贝入队
        node.serial = serial;
        node.isEof = isEof;

        m_queue.push_back(std::move(node));
        m_condNotEmpty.notify_one();                            // 唤醒下游消费线程
        return true;
    }

    bool pop(FrameNode<T>& outNode, bool block = true) {        // 弹出帧供消费 (支持阻塞/非阻塞)
        std::unique_lock<std::mutex> lock(m_mutex);
        if (block) {
            m_condNotEmpty.wait(lock, [&] {                     // 队列空时阻塞等待新帧到来
                return m_abort || !m_queue.empty();
                });
        }

        if (m_abort || m_queue.empty()) return false;

        outNode = std::move(m_queue.front());
        m_queue.pop_front();

        m_condNotFull.notify_one();                             // 腾出位置，唤醒解码线程继续产帧
        return true;
    }

    bool empty() const {                                        // 线程安全判空
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_queue.empty();
    }

    int size() const {                                          // 线程安全获取当前帧数
        std::lock_guard<std::mutex> lock(m_mutex);
        return (int)m_queue.size();
    }

private:
    std::deque<FrameNode<T>> m_queue;                           // 底层帧队列
    mutable std::mutex m_mutex;                                 // 互斥锁
    std::condition_variable m_condNotEmpty;                     // 非空条件变量
    std::condition_variable m_condNotFull;                      // 未满条件变量

    int m_maxFrames = 5;                                        // 容量上限
    int m_serial = 0;                                           // 当前序列号
    bool m_abort = false;                                       // 中止退出标志
};