#pragma once

#include <iostream>
#include <stdexcept>
#include <utility>

template <typename T>
class CircularQueue
{
private:
    T *arr;
    int front;
    int rear;
    int capacity;
    int count;

public:
    explicit CircularQueue(int cap = 5)
        : front(-1), rear(-1), capacity(cap), count(0)
    {
        if (capacity <= 0)
            throw std::invalid_argument(
                "Queue capacity must be positive.");

        arr = new T[capacity]{};
    }

    ~CircularQueue()
    {
        delete[] arr;
    }

    CircularQueue(const CircularQueue &) = delete;
    CircularQueue &operator=(const CircularQueue &) = delete;

    bool enqueue(T val)
    {
        if (isFull())
            return false;

        if (isEmpty())
        {
            front = 0;
            rear = -1;
        }

        rear = (rear + 1) % capacity;
        arr[rear] = std::move(val);
        count++;

        return true;
    }

    bool dequeue()
    {
        if (isEmpty())
            return false;

        arr[front] = T{};
        front = (front + 1) % capacity;
        count--;

        if (isEmpty())
        {
            front = -1;
            rear = -1;
        }

        return true;
    }

    const T &peek() const
    {
        if (isEmpty())
            throw std::underflow_error(
                "No Element to Peek.");

        return arr[front];
    }

    bool isEmpty() const
    {
        return count == 0;
    }

    bool isFull() const
    {
        return count == capacity;
    }

    int size() const
    {
        return count;
    }

    void display() const
    {
        std::cout << "[ ";

        for (int i = 0; i < count; i++)
        {
            std::cout << arr[(front + i) % capacity]
                      << " ";
        }

        std::cout << "]\n";
    }
};