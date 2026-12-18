from importlib.metadata import PackageNotFoundError
from importlib.metadata import version as _distribution_version

from ._csplendor import (
    Action,
    ActionEncoderV3,
    ActionEncoderV5,
    ActionType,
    Board,
    Card,
    ExactMateSearchConfig,
    ExactMateSearchResult,
    Game,
    GameEndReason,
    GemType,
    MateOrderHints,
    MateSearchCancellationToken,
    NearMateSearchConfig,
    NearMateSearchResult,
    Noble,
    PlayerState,
    RootMateProbeConfig,
    RootMateProbeResult,
    StateEncoder,
    V3SearchConfig,
    V3SearchSession,
    available_memory_bytes,
    default_mate_jobs,
    exact_mate_search,
    get_all_cards,
    get_all_nobles,
    get_card,
    get_noble,
    near_mate_probability_cpp,
    near_mate_search,
    physical_core_count,
    resolve_max_memo_states,
    root_mate_probe,
    solve_reveal_verified_frontier_cpp,
    solve_reveal_verified_mate_cpp,
    solve_visible_only_winner_cpp,
    solver_memory_budget_bytes,
    v3_semantic_group_id,
    v5_semantic_group_id,
)
from .gem_colors import (
    GEM_NAMES as GEM_NAMES,
)
from .gem_colors import (
    GEM_SYMBOLS as GEM_SYMBOLS,
)
from .gem_colors import (
    GEM_USI_SYMBOLS as GEM_USI_SYMBOLS,
)
from .mate_depth import (
    MATE_ANYTIME_SEARCH_FORMAT,
    MATE_DEPTH_SEARCH_FORMAT,
    search_reveal_verified_mate_anytime,
    search_reveal_verified_mate_depths,
)
from .mate_frontier import (
    decode_mate_frontier_state,
    encode_mate_frontier_state,
    expand_mate_frontier,
    load_mate_frontier_game,
)
from .mate_session import MATE_SEARCH_SESSION_FORMAT, MateSearchSession
from .near_mate import NEAR_MATE_FORMAT, search_near_mate

try:
    __version__ = _distribution_version("csplendor")
except PackageNotFoundError:
    # A direct import from an unpacked source tree has no distribution
    # metadata. Release and installed builds always take the canonical value
    # from pyproject.toml through their installed metadata.
    __version__ = "0+unknown"
__all__ = [
    "GameEndReason",
    "GemType", "ActionType", "Card", "Noble", "Action",
    "PlayerState", "Board", "Game",
    "get_card", "get_noble", "get_all_cards", "get_all_nobles",
    "ActionEncoderV3", "ActionEncoderV5", "StateEncoder",
    "V3SearchConfig", "V3SearchSession", "v3_semantic_group_id",
    "v5_semantic_group_id",
    "MateOrderHints",
    "near_mate_probability_cpp",
    "near_mate_search",
    "exact_mate_search",
    "available_memory_bytes",
    "default_mate_jobs",
    "physical_core_count",
    "solver_memory_budget_bytes",
    "resolve_max_memo_states",
    "ExactMateSearchConfig",
    "ExactMateSearchResult",
    "NearMateSearchConfig",
    "NearMateSearchResult",
    "root_mate_probe",
    "RootMateProbeConfig",
    "RootMateProbeResult",
    "NEAR_MATE_FORMAT",
    "search_near_mate",
    "solve_reveal_verified_frontier_cpp",
    "solve_reveal_verified_mate_cpp",
    "solve_visible_only_winner_cpp",
    "decode_mate_frontier_state", "encode_mate_frontier_state",
    "expand_mate_frontier", "load_mate_frontier_game",
    "MATE_DEPTH_SEARCH_FORMAT", "search_reveal_verified_mate_depths",
    "MateSearchCancellationToken",
    "MATE_SEARCH_SESSION_FORMAT", "MateSearchSession",
    "MATE_ANYTIME_SEARCH_FORMAT", "search_reveal_verified_mate_anytime",
]
