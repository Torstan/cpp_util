#ifndef IMMUTABLE_CONTAINER_PACKED_STRING_H_
#define IMMUTABLE_CONTAINER_PACKED_STRING_H_

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace immutable_container {

template <typename Key, typename Value, std::size_t TargetBytes>
class ZipList;

template <typename Key, typename Value, typename RefCountPolicy, typename Offset>
class CompactBlock;

namespace detail {
template <typename Value, typename Offset, std::size_t HeaderBytes, std::size_t MaxBytes>
struct CompactLayout;
}  // namespace detail

class PackedString {
 public:
  PackedString() noexcept { SetShortEmpty(); }

  PackedString(const char* text) : PackedString(text, text == nullptr ? 0 : std::strlen(text)) {}

  PackedString(const std::string& text) : PackedString(text.data(), text.size()) {}

  PackedString(std::string_view text) : PackedString(text.data(), text.size()) {}

  PackedString(const char* data, std::size_t size) { Assign(data, size); }

  PackedString(const PackedString& other) { Assign(other.Data(), other.Size()); }

  PackedString(PackedString&& other) noexcept { MoveFrom(&other); }

  PackedString& operator=(const PackedString& other) {
    if (this == &other) {
      return *this;
    }
    PackedString copy(other);
    Swap(&copy);
    return *this;
  }

  PackedString& operator=(PackedString&& other) noexcept {
    if (this == &other) {
      return *this;
    }
    Clear();
    MoveFrom(&other);
    return *this;
  }

  ~PackedString() { Clear(); }

  std::size_t Size() const noexcept {
    return IsShort() ? storage_.short_value.size : storage_.long_value.size;
  }

  bool Empty() const noexcept { return Size() == 0; }

  const char* Data() const noexcept {
    return IsShort() ? storage_.short_value.data : storage_.long_value.data;
  }

  std::string_view View() const noexcept { return std::string_view(Data(), Size()); }

  std::string ToString() const { return std::string(Data(), Size()); }

  friend bool operator==(const PackedString& left, const PackedString& right) noexcept {
    return left.View() == right.View();
  }

  friend bool operator!=(const PackedString& left, const PackedString& right) noexcept {
    return !(left == right);
  }

  friend bool operator<(const PackedString& left, const PackedString& right) noexcept {
    return left.View() < right.View();
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  static constexpr std::size_t DebugInlineCapacityForTest() noexcept { return kInlineCapacity; }

  bool DebugIsInlineForTest() const noexcept { return IsShort(); }
#endif

 private:
  template <typename Key, typename Value, std::size_t TargetBytes>
  friend class ZipList;
  template <typename Key, typename Value, typename RefCountPolicy, typename Offset>
  friend class CompactBlock;
  template <typename Value, typename Offset, std::size_t HeaderBytes, std::size_t MaxBytes>
  friend struct detail::CompactLayout;

  enum class Mode : std::uint8_t { kShort = 0, kOwnedLong = 1, kBorrowed = 2 };

  static constexpr std::size_t kInlineCapacity = 14;
  static constexpr std::size_t kMaxLongSize = std::numeric_limits<std::uint32_t>::max();

  union Storage {
    struct ShortValue {
      char data[kInlineCapacity];
      std::uint8_t size;
      std::uint8_t tag;
    } short_value;

    struct LongValue {
      const char* data;
      std::uint32_t size;
      std::uint8_t reserved[3];
      std::uint8_t tag;
    } long_value;
  };
  static_assert(sizeof(const char*) == 8, "PackedString requires 64-bit pointers");
  static_assert(offsetof(Storage::ShortValue, tag) == 15 && offsetof(Storage::LongValue, tag) == 15,
                "PackedString tag byte must occupy offset 15");

  static PackedString Borrowed(const char* data, std::size_t size) noexcept {
    assert(size <= kMaxLongSize && (size == 0 || data != nullptr));
    PackedString result;
    if (size != 0 && size <= kMaxLongSize) {
      result.storage_.long_value = {
          data, static_cast<std::uint32_t>(size), {}, ToTag(Mode::kBorrowed)};
    }
    return result;
  }

  void Assign(const char* data, std::size_t size) {
    if (size > kMaxLongSize) {
      throw std::length_error("PackedString length exceeds uint32_t max");
    }
    if (size != 0 && data == nullptr) {
      throw std::invalid_argument("PackedString data is null");
    }
    if (size <= kInlineCapacity) {
      storage_.short_value.size = static_cast<std::uint8_t>(size);
      if (size != 0) {
        std::memcpy(storage_.short_value.data, data, size);
      }
      // Inline short storage does not allocate.
      // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
      storage_.short_value.tag = ToTag(Mode::kShort);
      return;
    }

    char* copy = new char[size];
    std::memcpy(copy, data, size);
    storage_.long_value = {copy, static_cast<std::uint32_t>(size), {}, ToTag(Mode::kOwnedLong)};
  }

  void Clear() noexcept {
    if (ModeValue() == Mode::kOwnedLong) {
      // Tag byte 15 distinguishes owned long buffers from borrowed/short storage.
      // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDelete,clang-analyzer-unix.MismatchedDeallocator)
      delete[] storage_.long_value.data;
    }
    SetShortEmpty();
  }

  void MoveFrom(PackedString* other) noexcept {
    storage_ = other->storage_;
    other->SetShortEmpty();
  }

  void Swap(PackedString* other) noexcept { std::swap(storage_, other->storage_); }

  static constexpr std::uint8_t ToTag(Mode mode) noexcept {
    return static_cast<std::uint8_t>(mode);
  }

  Mode ModeValue() const noexcept {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&storage_);
    return static_cast<Mode>(bytes[15]);
  }

  bool IsBorrowed() const noexcept { return ModeValue() == Mode::kBorrowed; }

  bool IsShort() const noexcept { return ModeValue() == Mode::kShort; }

  void SetShortEmpty() noexcept {
    storage_.short_value.size = 0;
    storage_.short_value.tag = ToTag(Mode::kShort);
  }

  Storage storage_;
};

static_assert(sizeof(PackedString) == 16, "PackedString must be 16 bytes");

struct PackedStringLess {
  using is_transparent = void;

  static bool LessViews(std::string_view left, std::string_view right) noexcept {
    return left < right;
  }

  bool operator()(const PackedString& left, const PackedString& right) const noexcept {
    return LessViews(left.View(), right.View());
  }

  bool operator()(std::string_view left, const PackedString& right) const noexcept {
    return LessViews(left, right.View());
  }

  bool operator()(const PackedString& left, std::string_view right) const noexcept {
    return LessViews(left.View(), right);
  }
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_PACKED_STRING_H_
