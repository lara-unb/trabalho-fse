# Nome do projeto

Em duas ou três frases: o que este projeto faz, para quê e para quem. Exemplo: "Lê os dados de um sensor IMU YostLab
3-Space pela USB e publica a orientação em um tópico ROS 2, para uso no controle do triciclo do Projeto EMA."

![Troque por uma foto ou GIF do projeto funcionando, guardado em docs/midia/](docs/midia/exemplo.png)

| | |
|---|---|
| **Contexto no LARA** | projeto, linha de pesquisa ou disciplina a que pertence |
| **Responsável** | nome e contato de quem responde pelo repositório |
| **Situação** | ativo · concluído · arquivado |
| **Trabalho relacionado** | TCC, dissertação, tese ou artigo (link) |

## Como começar

| Passo | Para quê | Onde |
|---|---|---|
| 1. Ver funcionando | entender o que o projeto faz antes de instalar | [Demonstração](#demonstração) |
| 2. Rodar | instalar e executar do zero | [Como instalar](#como-instalar) e [Como rodar](#como-rodar) |
| 3. Modificar | saber onde mexer e como enviar a mudança | [Estrutura](#estrutura) e [Como contribuir](#como-contribuir) |

## Como instalar

Do zero, em um computador limpo:

```bash
git clone <endereço do repositório, no botão verde Code>
cd <nome do repositório>
python -m venv .venv
.venv\Scripts\activate
pip install -r requirements.txt
```

No Linux ou macOS, troque a ativação por `source .venv/bin/activate`.

## Como rodar

```bash
python src/principal.py --config config/config.example.yaml
```

O que deve aparecer: descreva a saída esperada.

## Demonstração

Mostre o projeto funcionando: é a prova para quem vai continuar o trabalho e o que faz o repositório servir de
portfólio. Vale foto da montagem, GIF ou vídeo curto do robô, gráfico de resultado ou a saída real de um comando,
com a data. Guarde as imagens em `docs/midia/` e vídeos longos no YouTube, com o link aqui.

![Montagem do sensor no triciclo](docs/midia/exemplo.png)

| O que | Resultado | Como reproduzir |
|---|---|---|
| ex.: erro da orientação parado por 10 min | ex.: deriva de 0,8° | `python src/principal.py --teste-deriva` |

## Estrutura

| Pasta | O que tem |
|---|---|
| `src/` | código do projeto |
| `tests/` | testes |
| `config/` | arquivos de configuração (só exemplos sem valores reais) |
| `docs/` | documentação extra e registros de decisão (`docs/adr/`) |

## Hardware e interfaces

Equipamentos, conexões, pinagem, portas e tópicos ROS que o projeto usa. Exemplo:

| Item | Detalhe |
|---|---|
| Sensor | IMU YostLab 3-Space, USB |
| Porta | `COM3` no Windows, `/dev/ttyACM0` no Linux |
| Tópico publicado | `/imu/orientacao` (`sensor_msgs/Imu`, 100 Hz) |

## Ambiente testado

Onde o projeto funcionou pela última vez. Atualize sempre que testar de novo: é o que permite rodar o projeto daqui
a alguns anos, mesmo depois que essas versões perderem o suporte.

| Item | Versão |
|---|---|
| Sistema operacional | Ubuntu 24.04 |
| Python | 3.12 |
| ROS | ROS 2 Jazzy (ou "não usa") |
| Placa e firmware | ex.: ESP32 com PlatformIO `espressif32@6.9.0` (ou "não usa") |
| Último teste | dd/mm/aaaa, por quem |

Se o projeto usa uma versão sem suporte (ROS 1, Python 2), escreva **por quê**, por exemplo: "ROS 1 Noetic: o driver
do sensor só existe para ROS 1". É permitido, mas precisa estar escrito. Veja o
[`exemplo-ros1`](https://github.com/Lara-UnB-Staging/exemplo-ros1).

## Como contribuir

Siga o [guia de contribuição do LARA](https://github.com/lara-unb/.github/blob/main/CONTRIBUTING.md). Antes de
juntar na `main`, confira o [checklist](https://github.com/lara-unb/.github/blob/main/CHECKLIST.md).

## Como citar

Use o botão **Cite this repository** (arquivo `CITATION.cff`). Para ter um DOI, ligue o repositório ao
[Zenodo](https://docs.github.com/en/repositories/archiving-a-github-repository/referencing-and-citing-content): cada
*release* vira uma versão arquivada e citável, que continua existindo mesmo se o repositório mudar de lugar.

## Licença

[MIT](LICENSE).
