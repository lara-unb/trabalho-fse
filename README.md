# trabalho-fse

Este repositório foi criado a partir do modelo de projeto do LARA (UnB) e ainda não tem o trabalho próprio. O código atual, em `src/principal.py`, lê um arquivo de configuração YAML com `porta`, `taxa_hz` e `topico` e imprime o que faria com eles. [PREENCHER]: o que o projeto faz de fato, para quê e com qual equipamento.

| | |
|---|---|
| **Contexto no LARA** | [PREENCHER] |
| **Responsável** | [PREENCHER] |
| **Situação** | [PREENCHER] (ativo · concluído · arquivado) |
| **Trabalho relacionado** | [PREENCHER] |

## Como instalar

Em um computador limpo:

```bash
git clone https://github.com/lara-unb/trabalho-fse.git
cd trabalho-fse
python -m venv .venv
.venv\Scripts\activate
pip install -r requirements.txt
```

No Linux ou macOS, troque a ativação por `source .venv/bin/activate`.

Dependências: `pyyaml>=6.0` (em `requirements.txt`). Para os testes, é preciso também `pytest`, que não está listado em `requirements.txt` [PREENCHER: confirmar se deve ser adicionado].

## Como rodar

```bash
python src/principal.py --config config/config.example.yaml
```

Saída esperada, com o arquivo de exemplo:

```
Lendo COM3 a 100 Hz e publicando em /imu/orientacao
```

Para usar uma configuração própria, copie `config/config.example.yaml` para `config/config.yaml` (arquivo ignorado pelo git) e rode com `--config config/config.yaml`.

Testes, na raiz do repositório:

```bash
python -m pytest
```

## Estrutura

| Caminho | O que tem |
|---|---|
| `src/` | código do projeto (`principal.py`: ponto de entrada) |
| `tests/` | testes (`test_principal.py`) |
| `config/` | `config.example.yaml`, arquivo de configuração de exemplo |
| `docs/` | documentação extra e registros de decisão (`docs/adr/`, com modelo em `0000-modelo.md`) |
| `docs/midia/` | imagens do projeto (`exemplo.png` é um marcador do modelo) |
| `.github/workflows/` | automações do GitHub: `qualidade.yml` e `scorecard.yml` |
| `CHANGELOG.md` | registro de mudanças |
| `CITATION.cff` | dados para citar o repositório |
| `LICENSE` | licença do projeto [PREENCHER: confirmar o tipo] |

## Hardware

| Item | Detalhe |
|---|---|
| Equipamento | [PREENCHER] |
| Conexão | [PREENCHER] |
| Porta (configuração de exemplo) | `COM3` |
| Taxa (configuração de exemplo) | 100 Hz |
| Tópico (configuração de exemplo) | `/imu/orientacao` |

Os valores da configuração de exemplo são só um exemplo. [PREENCHER]: confirmar o equipamento real e os valores usados.

## Arquivos principais

=== src/principal.py
```python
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
```

=== config/config.example.yaml
```yaml
porta: COM3
taxa_hz: 100
topico: /imu/orientacao
```

=== tests/test_principal.py
```python
"""Testes do ponto de entrada (``src/principal.py``).

Rode com ``python -m pytest`` na raiz do repositório.
"""

from pathlib import Path

from src.principal import carregar


def test_carrega_exemplo():
    """O arquivo de exemplo precisa abrir e trazer a taxa de amostragem esperada."""
    config = carregar(Path(__file__).parent.parent / "config" / "config.example.yaml")
    assert config["taxa_hz"] == 100
```

=== requirements.txt
```text
pyyaml>=6.0
```

## Responsável e licença

[PREENCHER]: quem responde pelo repositório e o contato.
