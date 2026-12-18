import numpy as np

from csplendor import Game, StateEncoder


def test_state_encoder_returns_stable_feature_vectors():
    game = Game(seed=42)

    numpy_features = StateEncoder.encode_numpy(game)
    cpp_features = np.asarray(StateEncoder.encode(game), dtype=np.float32)
    cpp_canonical = np.asarray(StateEncoder.encode_canonical(game, 1), dtype=np.float32)

    assert numpy_features.shape == (196,)
    assert cpp_features.shape == (196,)
    assert cpp_canonical.shape == (196,)
    assert np.isfinite(numpy_features).all()
    assert np.isfinite(cpp_canonical).all()
    assert numpy_features.tobytes() == cpp_features.tobytes()
