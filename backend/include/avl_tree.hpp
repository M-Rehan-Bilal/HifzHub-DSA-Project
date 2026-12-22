#pragma once

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <vector>

// T must provide operator< and operator>.
template <typename T>
class AVLTree
{
private:
    struct Node
    {
        T data;
        Node *left;
        Node *right;
        int height;

        Node(const T &val) : data(val), left(nullptr), right(nullptr), height(1) {}
    };

    Node *root;

    int height(Node *n) const
    {
        if (n == nullptr)
            return 0;
        return n->height;
    }

    int getBalance(Node *n) const
    {
        if (n == nullptr)
            return 0;

        return height(n->left) - height(n->right);
    }
    Node *rightRotate(Node *y)
    {
        if (y == nullptr)
            return nullptr;

        Node *x = y->left;
        Node *t2 = x->right;
        x->right = y;
        y->left = t2;

        y->height = 1 + std::max(height(y->left), height(y->right));
        x->height = 1 + std::max(height(x->left), height(x->right));

        return x;
    }
    Node *leftRotate(Node *x)
    {
        if (x == nullptr)
            return nullptr;

        Node *y = x->right;
        Node *t2 = y->left;
        y->left = x;
        x->right = t2;

        x->height = 1 + std::max(height(x->left), height(x->right));
        y->height = 1 + std::max(height(y->left), height(y->right));

        return y;
    }
    Node *minValueNode(Node *node) const
    {
        if (node == nullptr)
            return nullptr;
        while (node->left != nullptr)
        {
            node = node->left;
        }
        return node;
    }

    Node *insertHelper(Node *node, const T &val)
    {
        if (node == nullptr)
            return new Node(val);

        if (val < node->data)
        {
            node->left = insertHelper(node->left, val);
        }
        else
        {
            node->right = insertHelper(node->right, val);
        }

        node->height = 1 + std::max(height(node->left), height(node->right));

        int balanceFactor = getBalance(node);

        // LL Case
        if (balanceFactor > 1 && val < node->left->data)
        {
            return rightRotate(node);
        }
        // RR Case
        if (balanceFactor < -1 && val > node->right->data)
        {
            return leftRotate(node);
        }
        // LR Case
        if (balanceFactor > 1 && val > node->left->data)
        {
            node->left = leftRotate(node->left);
            return rightRotate(node);
        }
        // RL Case
        if (balanceFactor < -1 && val < node->right->data)
        {
            node->right = rightRotate(node->right);
            return leftRotate(node);
        }

        return node;
    }
    Node *removeHelper(Node *node, const T &val)
    {
        if (node == nullptr)
            return nullptr;

        if (val < node->data)
            node->left = removeHelper(node->left, val);
        else if (val > node->data)
            node->right = removeHelper(node->right, val);
        else
        {
            // case 1: only left child
            if (node->right == nullptr)
            {
                Node *temp = node->left;
                delete node;
                return temp;
            }
            // case 2: only right child
            else if (node->left == nullptr)
            {
                Node *temp = node->right;
                delete node;
                return temp;
            }
            // case 3: if there are 2 children
            else
            {
                Node *inorderSuccessor = minValueNode(node->right);
                T successor = inorderSuccessor->data; // copy, the successor node is deleted below
                node->data = successor;
                node->right = removeHelper(node->right, successor);
            }
        }

        // Rotation Cases

        if (node == nullptr)
            return nullptr;

        node->height = 1 + std::max(height(node->left), height(node->right));
        int balanceFactor = getBalance(node);

        // LL Case
        if (balanceFactor > 1 && getBalance(node->left) >= 0)
        {
            return rightRotate(node);
        }
        // RR Case
        if (balanceFactor < -1 && getBalance(node->right) <= 0)
        {
            return leftRotate(node);
        }
        // LR Case
        if (balanceFactor > 1 && getBalance(node->left) < 0)
        {
            node->left = leftRotate(node->left);
            return rightRotate(node);
        }
        // RL Case
        if (balanceFactor < -1 && getBalance(node->right) > 0)
        {
            node->right = rightRotate(node->right);
            return leftRotate(node);
        }

        return node;
    }
    bool searchHelper(Node *node, const T &val) const
    {
        if (node == nullptr)
            return false;
        if (val < node->data)
            return searchHelper(node->left, val);
        else if (val > node->data)
            return searchHelper(node->right, val);
        return true;
    }
    void inorderHelper(Node *node) const
    {
        if (node == nullptr)
            return;
        inorderHelper(node->left);
        std::cout << node->data << " ";
        inorderHelper(node->right);
    }
    void preorderHelper(Node *node) const
    {
        if (node == nullptr)
            return;
        std::cout << node->data << " ";
        preorderHelper(node->left);
        preorderHelper(node->right);
    }
    void destroyTree(Node *node)
    {
        if (node == nullptr)
            return;
        destroyTree(node->left);
        destroyTree(node->right);
        delete node;
    }

    void printPreorderWithBFHelper(Node *node) const
    {
        if (node == nullptr)
            return;
        std::cout << node->data << "(BF: " << getBalance(node) << ") ";
        printPreorderWithBFHelper(node->left);
        printPreorderWithBFHelper(node->right);
    }

    // Reverse in-order (right, node, left) with early stop after k values.
    // With keys ordered so the best rank is the largest, this yields the best first.
    void collectTopK(const Node *node, std::size_t k, std::vector<T> &out) const
    {
        if (node == nullptr || out.size() >= k)
            return;
        collectTopK(node->right, k, out);
        if (out.size() < k)
            out.push_back(node->data);
        collectTopK(node->left, k, out);
    }

public:
    AVLTree() : root(nullptr) {}
    ~AVLTree()
    {
        clear();
    }

    // A copy would share nodes and free them twice.
    AVLTree(const AVLTree &) = delete;
    AVLTree &operator=(const AVLTree &) = delete;

    void insert(const T &val)
    {
        root = insertHelper(root, val);
    }

    void remove(const T &val)
    {
        root = removeHelper(root, val);
    }
    bool search(const T &val) const
    {
        return searchHelper(root, val);
    }
    int getHeight() const
    {
        return height(root);
    }
    void inorder() const
    {
        std::cout << "[ ";
        inorderHelper(root);
        std::cout << "]" << std::endl;
    }
    void preorder() const
    {
        std::cout << "[ ";
        preorderHelper(root);
        std::cout << "]" << std::endl;
    }
    void clear()
    {
        destroyTree(root);
        root = nullptr;
    }
    void printPreorderWithBF() const
    {
        std::cout << "[ ";
        printPreorderWithBFHelper(root);
        std::cout << "]" << std::endl;
    }

    // The k largest values, largest first.
    std::vector<T> topK(std::size_t k) const
    {
        std::vector<T> out;
        collectTopK(root, k, out);
        return out;
    }
};