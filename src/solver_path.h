#ifndef CSPLENDOR_SOLVER_PATH_H
#define CSPLENDOR_SOLVER_PATH_H

#include <cstddef>
#include <unordered_set>
#include <vector>

namespace csplendor::solver_internal {

// Keys on the current recursion path: a contiguous stack for a bounded depth,
// a hash set otherwise.
template <typename Key, typename Hash> class RecursionPath {
public:
  using key_type = Key;

  explicit RecursionPath(size_t reserve_capacity = 32,
                         bool bounded_depth = true)
      : use_stack_(bounded_depth) {
    if (use_stack_)
      stack_.reserve(reserve_capacity);
  }

  bool contains(const Key &key) const {
    if (!use_stack_)
      return set_.find(key) != set_.end();

    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
      if (*it == key)
        return true;
    return false;
  }

  bool empty() const noexcept {
    return use_stack_ ? stack_.empty() : set_.empty();
  }

  size_t size() const noexcept {
    return use_stack_ ? stack_.size() : set_.size();
  }

  void push(const Key &key) {
    if (use_stack_)
      stack_.push_back(key);
    else
      set_.insert(key);
  }

  void pop(const Key &key) noexcept {
    if (use_stack_)
      stack_.pop_back();
    else
      set_.erase(key);
  }

private:
  bool use_stack_ = false;
  std::vector<Key> stack_;
  std::unordered_set<Key, Hash> set_;
};

template <typename Path> class ScopedPathEntry {
public:
  ScopedPathEntry(Path &path, const typename Path::key_type &key)
      : path_(path), key_(key) {
    path_.push(key_);
  }
  ScopedPathEntry(Path &, typename Path::key_type &&) = delete;

  ScopedPathEntry(const ScopedPathEntry &) = delete;
  ScopedPathEntry &operator=(const ScopedPathEntry &) = delete;

  ~ScopedPathEntry() { path_.pop(key_); }

private:
  Path &path_;
  const typename Path::key_type &key_;
};

} // namespace csplendor::solver_internal

#endif // CSPLENDOR_SOLVER_PATH_H
