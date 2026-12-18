// Fixed values of the platform-independent random streams (src/portable_rng.h):
// the rules' deck shuffles and the determinization depend on them, so they
// must not change with the compiler or the standard library.
#include "game.h"
#include "portable_rng.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void test_portable_rng_stream() {
  PortableRng stream(0);
  for (uint64_t value : {16294208416658607535ULL, 7960286522194355700ULL,
                         487617019471545679ULL, 17909611376780542444ULL,
                         1961750202426094747ULL})
    require(stream.next_u64() == value, "PortableRng stream changed");

  PortableRng bounded(42);
  for (uint64_t value : {3, 1, 8, 4, 0, 2, 5, 8})
    require(bounded.uniform_bounded(10) == value, "uniform_bounded changed");
  bool rejected = false;
  try {
    (void)bounded.uniform_bounded(0);
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  require(rejected, "uniform_bounded(0) must be rejected");
}

void test_portable_shuffles() {
  std::array<int, 8> values = {0, 1, 2, 3, 4, 5, 6, 7};
  PortableRng shuffle_rng(123);
  portable_shuffle(values.begin(), values.end(), shuffle_rng);
  require(values == std::array<int, 8>{6, 0, 7, 2, 1, 4, 5, 3},
          "portable_shuffle changed");

  std::array<int, 8> even = {0, 1, 2, 3, 4, 5, 6, 7};
  std::mt19937 even_rng(123);
  portable_mt19937_shuffle(even.begin(), even.end(), even_rng);
  require(even == std::array<int, 8>{3, 4, 6, 0, 1, 2, 5, 7},
          "portable_mt19937_shuffle (even length) changed");

  std::array<int, 9> odd = {0, 1, 2, 3, 4, 5, 6, 7, 8};
  std::mt19937 odd_rng(123);
  portable_mt19937_shuffle(odd.begin(), odd.end(), odd_rng);
  require(odd == std::array<int, 9>{0, 5, 3, 8, 4, 6, 2, 1, 7} &&
              odd_rng() == 974319580U,
          "portable_mt19937_shuffle (odd length) changed");

  std::mt19937 rejection_rng(2);
  require(portable_mt19937_bounded(rejection_rng, 2147483649U) == 397460743U &&
              rejection_rng() == 111352301U,
          "portable_mt19937_bounded rejection changed");
}

void test_portable_determinization() {
  Game root(42);
  Action reserve;
  bool found = false;
  for (const Action &action : root.legal_actions()) {
    if (action.type == RESERVE_DECK && action.deck_level == 0) {
      reserve = action;
      found = true;
      break;
    }
  }
  require(found && root.apply_trusted(reserve, false), "no deck reservation");
  const uint64_t public_key = root.board.observable_hash(1);
  const Game first = root.shuffled_clone_portable(1, 123);
  const Game repeated = root.shuffled_clone_portable(1, 123);
  const Game different = root.shuffled_clone_portable(1, 124);
  require(first.board.compute_hash_uncached() ==
                  repeated.board.compute_hash_uncached() &&
              first.board.compute_hash_uncached() !=
                  different.board.compute_hash_uncached(),
          "determinization is not reproducible from its seed");
  require(first.board.observable_hash(1) == public_key &&
              different.board.observable_hash(1) == public_key,
          "determinization changed what the observer sees");
}

} // namespace

int main() {
  try {
    test_portable_rng_stream();
    test_portable_shuffles();
    test_portable_determinization();
  } catch (const std::exception &exc) {
    std::cerr << exc.what() << '\n';
    return 1;
  }
  return 0;
}
