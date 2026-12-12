"""Testes do ponto de entrada (``src/principal.py``).

Rode com ``python -m pytest`` na raiz do repositório.
"""

from pathlib import Path

from src.principal import carregar


def test_carrega_exemplo():
    """O arquivo de exemplo precisa abrir e trazer a taxa de amostragem esperada."""
    config = carregar(Path(__file__).parent.parent / "config" / "config.example.yaml")
    assert config["taxa_hz"] == 100
