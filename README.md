# Ramona Wavetable

Sintetizador wavetable para **PlayStation Portable (PSP)**, com interface inspirada no Serum. Feito em C com SDL2 e PSPSDK, a partir da mesma base do *Ramona Granular*.

## Recursos

- **2 osciladores wavetable** (A e B) com posição na tabela, oitava, semitom, ajuste fino, unísono (até 4 vozes), detune, nível e pan
- **Sub-oscilador** (seno, triângulo, quadrada), **ruído**, **glide** e volume master
- Polifonia de 6 vozes, com mipmaps de 2048 a 16 amostras contra aliasing
- **Filtro** LP 12, LP 24, HP 12 e BP 12, com corte, ressonância, drive, mix e *key tracking*, mais envelope ADSR de amplitude
- **Modulação:** ENV 2 e dois LFOs (seno, triângulo, serra, quadrada e S+H) com destino selecionável: posição A, B ou A+B, corte, tom, volume ou pan
- **Efeitos:** distorção, chorus, delay e reverb
- **Sequenciador de 16 passos** com BPM, nota raiz, gate, duração (1/4 a 1/32), hold, transposição de oitava e geração aleatória

## Wavetables

As tabelas não vêm no repositório. Crie uma pasta `wavetables/` ao lado do `EBOOT.PBP` e coloque nela arquivos `.wav` no **formato Serum**:

- frames de 2048 amostras (outros tamanhos são lidos pelo chunk `clm ` e reamostrados)
- PCM 16 ou 24 bits, ou float 32 bits
- até 256 frames por tabela

Se a pasta estiver vazia ou não existir, o sintetizador usa uma tabela básica e mostra `SEM PASTA WAVETABLES`.

## Compilação

Você precisa do [PSPSDK](https://github.com/pspdev/pspdev) com SDL2 instalado e `psp-config` no `PATH`.

```sh
make
```

O resultado é o `EBOOT.PBP`.

## Instalação

Copie para o Memory Stick:

```
ms0:/PSP/GAME/RamonaWT/
├── EBOOT.PBP
└── wavetables/
    └── *.wav
```

## Controles

| Botão | Ação |
|---|---|
| **L / R** | Troca de aba (Osciladores, Filtro, Modulação, Efeitos, Sequenciador) |
| **Direcional** | Move a seleção entre os controles |
| **Analógico (vertical)** | Ajusta o valor selecionado; na tabela de um oscilador, percorre as wavetables |
| **X** | Aciona o item: liga/desliga, troca opção, abre o navegador de tabelas, ativa o passo |
| **O** | Volta o parâmetro ao valor padrão (no sequenciador, zera o tom do passo) |
| **Quadrado** (segurar) | Toca a nota para ouvir o som |
| **Start** | Liga/desliga o sequenciador |
| **Triângulo** | Hold do sequenciador |
| **Select** | Troca a duração dos passos |

No **navegador de tabelas**, use cima/baixo (ou o analógico) para andar 1 item, esquerda/direita para andar 10, **X** para carregar e **O** para cancelar.

## Arquivos

- `main.c` – código do Ramona Wavetable
- `main_granular.c` – código do Ramona Granular, mantido como referência (não entra no build)
- `Makefile` – build com PSPSDK

## Licença

[GPL-3.0](LICENSE)
