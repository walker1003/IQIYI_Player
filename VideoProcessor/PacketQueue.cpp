#include "PacketQueue.h"

extern "C" {
#include <libavcodec/avcodec.h>                                 // 引入 av_packet_clone / av_packet_free
}

PacketQueue::~PacketQueue() {
    abort();                                                    // 中止队列
    flush();                                                    // 释放全部残留包内存
}

void PacketQueue::start() {
    std::lock_guard<std::mutex> lock(m_mutex);                  // 复位中止标志
    m_abort = false;
}

void PacketQueue::abort() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);              // 置位中止标志
        m_abort = true;
    }
    m_condNotEmpty.notify_all();                                // 唤醒可能在 pop() 阻塞等待的解码线程
}

int PacketQueue::flush() {
    std::lock_guard<std::mutex> lock(m_mutex);                  // 加锁清空队列
    for (auto& node : m_queue) {
        if (node.pkt) {
            av_packet_free(&node.pkt);                          // 释放 FFmpeg 压缩包内存
        }
    }
    m_queue.clear();
    m_serial++;                                                 // 序列号 +1，作废所有旧包
    return m_serial;
}

bool PacketQueue::push(const AVPacket* pkt) {
    std::lock_guard<std::mutex> lock(m_mutex);                  // 加锁入队 (流控由外层 Demuxer 统一控制，避免音视频互相饿死)
    if (m_abort) return false;

    PacketNode node;
    node.serial = m_serial;                                     // 绑定当前序列号
    if (pkt) {
        node.pkt = av_packet_clone(pkt);                        // 拷贝引用计数 (极轻量，不拷贝实际码流内存)
        if (!node.pkt) return false;
    }
    else {
        node.pkt = nullptr;                                     // nullptr 作为文件读取结束 (EOF) 的哨兵包
    }

    m_queue.push_back(node);                                    // 放入队尾
    m_condNotEmpty.notify_one();                                // 唤醒对应解码线程取包
    return true;
}

bool PacketQueue::pop(AVPacket*& outPkt, int& outSerial, bool block) {
    std::unique_lock<std::mutex> lock(m_mutex);                 // 独占加锁
    if (block) {
        m_condNotEmpty.wait(lock, [&] {                         // 阻塞等待直至有包可取或队列中止
            return m_abort || !m_queue.empty();
            });
    }

    if (m_abort || m_queue.empty()) return false;               // 中止或空队列时返回 false

    PacketNode node = m_queue.front();
    m_queue.pop_front();
    outPkt = node.pkt;                                          // 移交包指针所有权
    outSerial = node.serial;                                    // 传出所属序列号
    return true;
}

int PacketQueue::serial() const {
    std::lock_guard<std::mutex> lock(m_mutex);                  // 线程安全读取序列号
    return m_serial;
}

int PacketQueue::size() const {
    std::lock_guard<std::mutex> lock(m_mutex);                  // 线程安全读取积压数量
    return (int)m_queue.size();
}