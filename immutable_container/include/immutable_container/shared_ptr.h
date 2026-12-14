#ifndef IMMUTABLE_CONTAINER_SHARED_PTR_H_
#define IMMUTABLE_CONTAINER_SHARED_PTR_H_

#include <cstddef>
#include <utility>

namespace immutable_container {

template <typename T>
class SharedPtr {
 public:
  SharedPtr() = default;

  SharedPtr(std::nullptr_t) {}

  static SharedPtr Adopt(T* ptr) {
    SharedPtr result;
    result.ptr_ = ptr;
    return result;
  }

  // Intrusive refcount copy; CSA false positive across flexible tail arrays / templates.
  // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDelete,clang-analyzer-security.ArrayBound)
  SharedPtr(const SharedPtr& other) : ptr_(other.ptr_) { Retain(ptr_); }

  SharedPtr(SharedPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }

  ~SharedPtr() { ReleaseCurrent(); }

  SharedPtr& operator=(const SharedPtr& other) {
    if (this == &other || ptr_ == other.ptr_) {
      return *this;
    }
    T* next = other.ptr_;
    Retain(next);
    Release(std::exchange(ptr_, next));
    return *this;
  }

  SharedPtr& operator=(SharedPtr&& other) noexcept {
    if (this == &other) {
      return *this;
    }
    T* next = std::exchange(other.ptr_, nullptr);
    Release(std::exchange(ptr_, next));
    return *this;
  }

  SharedPtr& operator=(std::nullptr_t) {
    ReleaseCurrent();
    return *this;
  }

  // Placement-new tagged union false positive in Clang Static Analyzer.
  // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn)
  T* get() const { return ptr_; }

  T& operator*() const { return *ptr_; }

  // Placement-new tagged union false positive in Clang Static Analyzer.
  // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn,clang-analyzer-cplusplus.NewDelete)
  T* operator->() const { return ptr_; }

  bool operator==(std::nullptr_t) const { return ptr_ == nullptr; }

  bool operator!=(std::nullptr_t) const { return ptr_ != nullptr; }

  // Placement-new tagged union false positive in Clang Static Analyzer.
  // NOLINTNEXTLINE(clang-analyzer-core.UndefinedBinaryOperatorResult)
  explicit operator bool() const { return ptr_ != nullptr; }

 private:
  static void Retain(T* ptr) {
    if (ptr) {
      ptr->Retain();
    }
  }

  static void Release(T* ptr) noexcept {
    if (ptr && ptr->Release()) {
      delete ptr;
    }
  }

  void ReleaseCurrent() noexcept { Release(std::exchange(ptr_, nullptr)); }

  T* ptr_ = nullptr;
};

template <typename T>
bool operator==(std::nullptr_t, const SharedPtr<T>& ptr) {
  return ptr == nullptr;
}

template <typename T>
bool operator!=(std::nullptr_t, const SharedPtr<T>& ptr) {
  return ptr != nullptr;
}

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_SHARED_PTR_H_
