# Linux2Phone

Linux2Phone transmite o áudio reproduzido num computador Linux para um dispositivo Android por Wi-Fi ou USB.

## Estado atual

Este repositorio contem a base do aplicativo desktop Linux:

- projeto CMake C++20;
- interface Qt 6/QML;
- configuracao de audio em 48 kHz, stereo e frames de 20 ms;
- captura da saída de áudio padrão através do PipeWire;
- codificação Opus em frames de 20 ms;
- envio UDP do protocolo Linux2Phone para um endereço configurável (porta 50005);
- camadas separadas para captura, rede e interface.

O receptor Android agora escuta UDP na porta `50005`, descodifica Opus com o codec do Android e reproduz o áudio. Descoberta automática, controles TCP e transmissão USB ainda não foram implementados.

Para testar a transmissão, use um receptor compatível com o protocolo Linux2Phone no endereço IP do telefone, porta UDP `50005`. A transmissão UDP não confirma que o receptor está conectado.

O cabeçalho UDP é serializado em little-endian e contém magic, sessão, sequência, timestamp monotônico em microssegundos, tamanho do payload e identificador do codec (`1` = Opus).

## Testes

```bash
cmake --build build
ctest --test-dir build --output-on-failure
```

## Compilar

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/linux2phone
```

## Compilar o Android

O projeto Android está em `android/` e requer Android SDK, JDK 17 e Gradle 8.9.

```bash
cd android
./gradlew assembleDebug
```

O APK é gerado em `android/app/build/outputs/apk/debug/app-debug.apk`. Instale-o no telefone, inicie a recepção e informe no Linux o endereço IP do telefone. Ambos devem estar na mesma rede Wi-Fi.

Se espelhar o telefone com `scrcpy` durante a transmissão, use `scrcpy --no-audio` para evitar que o áudio do Android seja desviado de volta para o computador.
