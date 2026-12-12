"""Ponto de entrada do projeto.

Lê o arquivo de configuração e mostra o que o programa vai fazer. Troque o conteúdo
de ``main`` pelo trabalho do seu projeto e mantenha uma docstring como esta no topo
de cada arquivo, dizendo em uma ou duas frases para que ele serve.

Exemplo de uso::

    python -m src.principal --config config/config.yaml
"""

import argparse
from pathlib import Path

import yaml


def carregar(caminho):
    """Lê um arquivo de configuração YAML.

    Args:
        caminho: Caminho do arquivo, por exemplo ``config/config.yaml``.

    Returns:
        Dicionário com as chaves do arquivo (``porta``, ``taxa_hz``, ``topico``...).

    Raises:
        FileNotFoundError: Se o arquivo não existir. Copie ``config.example.yaml``
            para ``config.yaml`` antes de rodar.
    """
    with Path(caminho).open(encoding="utf-8") as arquivo:
        # safe_load em vez de load: não executa código que esteja escrito no YAML.
        return yaml.safe_load(arquivo)


def main():
    """Lê os argumentos da linha de comando, carrega a configuração e inicia o programa."""
    parser = argparse.ArgumentParser(description="Exemplo de ponto de entrada do projeto.")
    parser.add_argument("--config", default="config/config.example.yaml",
                        help="arquivo de configuração (padrão: o de exemplo)")
    args = parser.parse_args()
    config = carregar(args.config)
    print(f"Lendo {config['porta']} a {config['taxa_hz']} Hz e publicando em {config['topico']}")


if __name__ == "__main__":
    main()
