# Transicao (VST3 + programa avulso)

## Compilar (Windows)
Opcao facil, sem instalar nada: crie um repositorio no GitHub, envie o conteudo desta pasta
(incluindo a pasta .github), abra a aba Actions e baixe o arquivo "Transicao-Windows".
Opcao local: Visual Studio 2022 (C++), CMake e Git; depois:
    cmake -B build
    cmake --build build --config Release
Copie Transicao.vst3 para C:\Program Files\Common Files\VST3 e atualize a lista de plugins no FL.

## Gravar os timbres (faca no programa Transicao.exe, e o mais facil)
1. Ligue o GO:KEYS no USB, com o driver da Roland instalado. Feche o FL.
2. Em Options > Audio/MIDI Settings, escolha a entrada de audio do GO:KEYS (ou a placa de som,
   ligada ao teclado por cabo) e desmarque "Mute audio input". Abaixe as caixas para nao dar microfonia.
3. Escolha no teclado o som (ex.: violino), a saida MIDI, o canal e o slot. Clique em Gravar timbre.
4. Se nao sair som, teste outro canal (1 ou 4).
Os timbres ficam em Documentos\Transicao e o VST3 carrega sozinho quando e aberto.

## Tocar no FL Studio
Adicione o Transicao no Channel Rack e toque pelo GO:KEYS. Desligue o Local Control do teclado
(ou abaixe o volume dele) para nao ouvir o som dobrado.
Se o Espaco der play no FL, clique no fundo do plugin e ative, no menu do wrapper, a opcao de
enviar as teclas para o plugin. O botao Agora faz a mesma coisa.

## Limites desta versao
- Cada nota dura ate 3 s (ainda sem loop).
- 4 slots, iguais para todos os projetos.
- Grava uma so intensidade de toque.
