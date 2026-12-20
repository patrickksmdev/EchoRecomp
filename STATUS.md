# echo-recomp — STATUS

Atualizado em: 2026-12-20

## Visão geral
Recompilação estática x86-64 Linux de *Final Fantasy Resonance* (UE5 Switch v1.0.1).
- Diretório do projeto: `/games/ffr-recomp/echo-recomp`
- Binário: `/games/ffr-recomp/echo-recomp/build/echo_recomp`
- **Regras:**
  - Nunca copiar/commitar arquivos do jogo (`/games/ffr-recomp/game`) no repositório.
  - **Sempre commitar** as alterações concluídas e **sempre atualizar** este `STATUS.md`.
- Diagnósticos headless usam `SDL_VIDEODRIVER=dummy`, `NIER_DATA=/tmp/nvn_data`, `ECHO_AUTO_INPUT=1`, `ECHO_DIAG_SKIP=1`, `ECHO_TRACE_FRAME=ingame`.

## Estado atual
- **Boot / Menu / In-game:** O jogo abre em janela no desktop (Wayland), passa pelo menu, pula a introdução, entra in-game com o personagem na tela rodando a **29.7 fps** (GPU 6.1 ms/frame, intervalo 2), permite andar pelo mapa sem crashes e a **UI já exibe os textos normalmente**.
- **Build:** Compila limpo via `cmake --build /games/ffr-recomp/echo-recomp/build -j$(nproc)`.

## Correções já concluídas
1. **Resolução dinâmica / tela preta in-game (`1x1` / `vp 0,0 0x0`):**
   - Arquivo: `runtime/src/hle_libc.c`
   - Causa: `hle_snprintf`, `hle_sprintf` e `hle_vsnprintf` não liam registradores de ponto flutuante ARM64 (`c->v[0..7]` / `va_list.vr_top`), formatando `%f` como `0.0` (o que fazia o jogo executar `Gamma 0.0`, `r.DynamicRes.MinScreenPercentage 0.0`, `r.DynamicRes.MaxScreenPercentage 0.0`, `foliage.DensityScale 0.0`).
   - Fix: Implementado formatador compatível com AAPCS64 (`aa64_format`). Validado em log (`Gamma 2.2`, `Min=60.0`, `Max=80.0`, `foliage.DensityScale=0.5`) e dump PPM (`f1001_rt29.ppm` `1728x972` com cena 3D completa).
2. **Modo de operação Switch (Docked):**
   - Arquivo: `runtime/src/hle_nn_os.c`
   - `nn::oe::GetCurrentFocusState` (`1`), `GetOperationMode` (`1` = Docked), `GetPerformanceMode` (`1` = Boost).
3. **Janela Wayland fechando no boot (`wp_fifo_manager_v1`):**
   - Arquivo: `runtime/src/nnsdk/nvn/window.cpp` (`nvnWindowFinalize`)
   - Causa: `nvnWindowFinalize` destruía o objeto `Window` sem destruir `VkSwapchainKHR` nem `VkSurfaceKHR`, causando `Attempted to create a second fifo surface for the wl_surface` ao recriar a janela.
   - Fix: Adicionado `vkQueueWaitIdle`, `nvn::touch::reset()`, `vkDestroySwapchainKHR` e `vkDestroySurfaceKHR` em `nvnWindowFinalize`.
4. **Crashes de jump table (`rt_dispatch: unknown target`):**
   - `generated/main_033.c`: adicionados labels `0x71011d507c`, `0x71011d509c`, `0x71011d50e8` em `f_71011d5000` / `f_71011d5034`.
   - `generated/main_850.c`: adicionados labels `0x710329cf48`, `0x710329cf50`, `0x710329cf58`, `0x710329cf64` em `f_710329ccac` / `f_710329ce90`.
   - `generated/main_1867.c`: adicionados labels `0x7106b8bb40`, `0x7106b8bb44`, `0x7106b8bb48`, `0x7106b8bb4c`, `0x7106b8bb50`, `0x7106b8bb54` (FreeType `gray_hline`).
   - `generated/main_1221.c`: adicionados labels `0x710461ab4c`, `0x710461ab58`, `0x710461ab64`, `0x710461ab70` em `f_710461ab40`, `0x710461abc8`, `0x710461abd4` em `f_710461abb8` e `0x710461ac18`, `0x710461ac24` em `f_710461abe0` (jump tables de `f_710461aac0` / `f_710461aafc`).
   - **Correção em massa / causa raiz (`tools/fix_jumptables.py`):** criado resolvedor inter-funções que lê o NSO `main`, rastreia `br -> add/sub -> ldr -> tbl_reg` e `cmp`/`and #mask` através dos callers, e corrige todos os alvos externos de jump tables divididas.
     - Passo 1 (não resolvidas): 608/680 jump tables resolvidas (incluindo `0x7102abeb94` em `f_7102abeb68`, chamada por `f_7102abeb3c`), 4.596 alvos externos adicionados em 687 owners / 573 callers (257 arquivos).
     - Passo 2 (parcialmente resolvidas — crash da batalha `0x7104ae4090`): estendido para todos os 5.937 sites `goto L_dispatch;`; **5.777/5.937 (97,3%)** resolvidas, corrigindo 19.265 alvos externos ausentes em 3.111 owners / 480 callers (223 arquivos), incluindo os 7 alvos que faltavam em `f_7104ae404c` (`0x7104ae4084`, `0x7104ae4090`, `0x7104ae409c`, `0x7104ae40a8`, `0x7104ae40b4`, `0x7104ae40bc`, `0x7104ae40c8`).
     - Recompilado limpo (`224/224`).
5. **Logs temporários já revertidos:**
   - `generated/main_692.c` (`[cfs]`, `[sp1]`)
   - `generated/main_982.c` (`[dyn1]`, `[dyn2]`, `[dyn_cvar]`)
   - `generated/main_983.c` (`[dyn_hist]`)
   - `generated/main_1163.c` (`[exec #]`)
   - `runtime/src/nnsdk/nvn/executor.cpp` (`[font_atlas]`) — mantido `ECHO_TRACE_FRAME=ingame` com `diag_prev_.draws > 600`.

   - **Crash de batalha (`too many guest rwlocks`):** `runtime/src/hle_nn_os.c` — migrado para hash table O(1) de 131.072 entradas com tombstone e `pthread_rwlock_destroy`.
   - **Áudio SDL2 (`nn::audio::AudioOut`):** 100% resolvido! Backend por handle (`GuestAudioOut[8]`), `AudioOutState` corrigido (`0=Started, 1=Stopped`), `ProcessResamplerBuffer` implementado, *downmix* 5.1 → stereo normalizado (`0.707f`), callback `256` samples (~5.3 ms) e poll de `5 ms` alinhados ao mixer de 5 ms da UE5.
   - **Load Save (`__dynamic_cast`):** 100% resolvido! Implementado `__dynamic_cast` Itanium C++ ABI em `runtime/src/hle_libc.c`.
   - **Crash handler (`main.c`):** handler para `SIGSEGV`/`SIGBUS`/`SIGABRT` com `guest pc`/`lr`/`x0..x2` e `backtrace()`.
   - **`nn::os::MultiWait` (`hle_nn_os.c`):** implementado (`InitializeMultiWait`, `FinalizeMultiWait`, `InitializeMultiWaitHolder`, `FinalizeMultiWaitHolder`, `LinkMultiWaitHolder`, `UnlinkMultiWaitHolder`, `WaitAny`, `TimedWaitAny`).
   - **`movie::Decoder` (`runtime/src/hle_movie.c`):** 100% funcional via FFmpeg (`AV_CODEC_ID_VP9` + `sws_scale` NV12)! Corrigida a ordem real dos 17 slots da vtable de `subsdk0` (`0x7100523998`), adicionadas as chaves `nv12-*` em `MediaData`, `memcpy` no buffer do jogo com `defer_free_out_buf` (elimina crash UAF na transição `MV_Title -> MV_Opening`), e `thread_type = FF_THREAD_SLICE` (4 threads) para reduzir a latência dos primeiros frames.
   - **`nn::oe::GetProgramTotalActiveTime` (`runtime/src/hle_nn_os.c`):** implementado com `CLOCK_MONOTONIC` em nanossegundos — era o relógio de sincronização que travava os vídeos no frame #1 (tela roxa escura `RGB=(1, 0, 1)`).
   - **Ciclo de vida de `nn::os::ThreadType` + `MultiWait` (`runtime/src/hle_nn_os.c`):** corrigida a atualização do estado em `ThreadType + 0x40` (`1=Initialized`, `3=Started`, `4=Terminated`, `0=NotInitialized`), retorno imediato em `mw_wait_any_impl` quando `cnt == 0`, e *round-robin* no `WaitAny`. Sem o estado `3`, `~ManaSwitchDecoder()` pulava `SignalEvent(ev_stop)` e `WaitThread()`, deixando `ManaSwitchDecoderWatchThread` zumbis rodando no mesmo stack `sp` e corrompendo índices de buffer (travava a introdução após alguns segundos). Validado em headless por 120s (`pkt#3060`, saída limpa da thread, zero stalls/warns).
   - **Barras pretas horizontais nos personagens em batalha (`2ae95e0`):** `runtime/src/nnsdk/nvn/program.cpp` e `executor.cpp`. Tanto o prepass (`58542865a67c52f9`) quanto o Base Pass (`b4f4b997dd5d15f5`) usam `DepthReplacing` (`gl_FragDepth` via `OpFDiv`), oscilando ±1 ULP nos dois sentidos entre passes na GPU desktop. Aplicado viés relativo `1.00000203f` (com clamp `min(..., 1.0f)`) em `gl_FragDepth` nos fragment shaders multi-RT (`>= 2` saídas `Output`, preservando prepasses) e `EQUAL -> GEQUAL` nos passes multi-RT sem escrita de profundidade (desligável via `sin_bias_fragdepth`). Validado com `spirv-val` (`vulkan1.1`) e confirmado in-game.
   - **Fogo quadriculado / fendas em labirinto (`38f3818` / `88e0ddf`):** `runtime/src/nnsdk/nvn/program.cpp`. Os shaders do fogo (`ec43bd071d361281` prepass, `249b43816e8bc739` base pass e variantes) quantizam as UVs com `floor(uv * N) + 0.5` antes de `OpImageSampleImplicitLod`. Trocado por `OpImageSampleExplicitLod ... Lod 0.0` (guardado por `sin_fix_fuego_lod`) e aplicado também nos caminhos async e warm pipeline (`88e0ddf`).
   - **Fechamento limpo via `Alt+F4`, botão X, `SDL_QUIT` e `SIGINT`/`SIGTERM` (`90cb0f7`):** `runtime/src/hle_nn_hid.c` e `runtime/src/main.c`. Tratamento de `SDL_QUIT`, `SDL_WINDOWEVENT_CLOSE` e `Alt+F4` em `hid_poll_locked()` com `request_clean_exit()` (`fflush(NULL)` + `_exit(0)`), e `SDL_NO_SIGNAL_HANDLERS=1` em `main.c` para que `Ctrl+C`/`SIGTERM` encerrem diretamente.
   - **Cores lavadas / duplo sRGB no KDE Wayland (`016d380`):** `runtime/src/nnsdk/nvn/window.cpp`. O loop de seleção de formato do swapchain não checava `colorSpace`, podendo escolher um `colorSpace` linear em vez de `VK_COLOR_SPACE_SRGB_NONLINEAR_KHR` e fazer o compositor aplicar `linear -> sRGB` uma segunda vez. Fixado para priorizar explicitamente `VK_FORMAT_R8G8B8A8_UNORM` + `VK_COLOR_SPACE_SRGB_NONLINEAR_KHR`.
   - **Fullscreen borderless + resize do swapchain (`48a8eef`):** `runtime/src/hle_nn_vi.c`, `runtime/src/hle_nn_hid.c` e `runtime/src/nnsdk/nvn/window.cpp`. Toggle via `F11` / `Alt+Enter` (e `ECHO_FULLSCREEN=1`), ocultando cursor em tela cheia, reutilizando `w.surface` e recriando o `VkSwapchainKHR` ao redimensionar ou receber `VK_ERROR_OUT_OF_DATE_KHR`.
   - **Crash ao invocar Esper / Bahamut (`6736e3b`):**
     - `generated/main_1915.c`: adicionados labels e dispatch de entrada da jump table dividida `f_7106e1c970 -> f_7106e1c9d4` (`0x7106e1ca1c`, `0x7106e1ca48`, `0x7106e1ca84`, `0x7106e1cacc`).
     - `runtime/src/nnsdk/nvn/program.cpp`: habilitadas tabelas de `c1` em `c1_allowed()` para os compute shaders `00e1432aa42c2650` e `60c9b226fe132a86`, corrigindo o GPU hang (`AMDGPU MODE1 reset`) ao invocar o Esper.
   - **Fallback automático de `NIER_DATA` no Linux (`a57e686`):** `runtime/src/main.c`. Quando `NIER_DATA` não está definida, define automaticamente `$XDG_CACHE_HOME/echo-recomp` (ou `~/.cache/echo-recomp`, ou `./nvn_data`), evitando cair em `/sdcard/NieR` e eliminando piscadas causadas por recompilação de pipelines entre execuções.
   - **Retângulos pretos no Bahamut + z-fighting no cenário (`e511aab`):** `runtime/src/nnsdk/nvn/objects.h`, `program.cpp` e `executor.cpp`. O `GEQUAL` + `+17 ULPs` em todos os shaders `DepthReplacing` multi-RT causava retângulos pretos nos quads sobrepostos do Bahamut, e `LEQUAL` global causava z-fighting no mapa. Restrito `EQUAL -> LEQUAL` + `-3 ULPs` (`0x3f7ffffdu`) exclusivamente ao Base Pass dos personagens/espers (`b4f4b997dd5d15f5`), mantendo o cenário em `EQUAL` puro.
    - **Menu de configurações overlay (Dear ImGui, SDL2 + Vulkan):** `third_party/imgui/` (local, ignorado por `.gitignore`), `CMakeLists.txt`, `runtime/src/nnsdk/nvn/menu.{h,cpp}`, `window.cpp`, `hle_nn_hid.c` e `hle_nn_os.c`. Abre/fecha com `F1` ou `Back+Start` (controle) e fecha com `Esc`. Intercepta eventos SDL via fila thread-safe (drenada no render thread) e pausa o input do jogo enquanto aberto. Abas: **Video** (Fullscreen borderless, contador de FPS via `sin_fps`, modo Docked/Handheld), **Audio** (volume master e mute aplicados em `nn::audio::AppendAudioOutBuffer`) e **Fixes** (`sin_bias_fragdepth`, `sin_fix_fuego_lod`). Persiste preferências em `$NIER_DATA/echo_settings.ini`. Validado em build limpo e smoke test headless (20s sem crashes).
    - **Suporte a mods RomFS em camadas (LayeredFS) + aba Mods no ImGui:** `runtime/src/hle_nn_fs.c` e `runtime/src/nnsdk/nvn/menu.cpp`. Carrega mods de `./mods/` (ou `ECHO_MODS_DIR`), aceitando tanto `<mod>/romfs/<rel>` quanto `<mod>/<rel>`. Faz override de arquivos em ordem alfabética (último mod vence) e **merge** de diretórios em `OpenDirectory` (`rom:/`) com deduplicação, permitindo mods de tradução UE5 que adicionam novos `.pak`/`.ucas`/`.utoc` em `FFRS/Content/Paks/` sem esconder os arquivos base. Estado habilitado/desabilitado salvo em `$NIER_DATA/disabled_mods.txt` e gerenciável pela nova aba **Mods** no menu ImGui (`F1`). Validado em headless com mod de teste (`OpenFile(rom:/UECommandLine.txt) -> ok [mod: test_ptbr]` e `OpenFile(rom:/FFRS/Content/Paks/zzz_test_mod_P.pak) -> ok [mod: test_ptbr]`).
    - **Crash ao trocar idioma nas opções (`nn::oe::ExecuteProgram`):** `runtime/src/main.c`, `runtime/src/hle_nn_os.c` e `runtime/src/hle_nn_fs.c`. Ao alterar o idioma, o jogo salva `save0:/OptionSaveData` e chama `nn::oe::ExecuteProgram(0, ...)` (noreturn) para reiniciar. Como não estava implementado e retornava `0`, o jogo entrava em loop e abortava (`signal 6`). Implementado `ExecuteProgram` com `fflush(NULL)` + `execv("/proc/self/exe", g_launch_argv)` para reiniciar o processo mantendo os argumentos/ambiente, além de stubs para `nn::oe::{Enter,Leave}ExitRequestHandlingSection` e `nn::account::PushOpenUsers`.
    - **Tela cheia persistente entre execuções:** `runtime/src/nnsdk/nvn/menu.{h,cpp}` e `runtime/src/hle_nn_vi.c`. Adicionada chave `fullscreen` em `$NIER_DATA/echo_settings.ini`; alternar via `F11`, `Alt+Enter` ou checkbox no menu ImGui salva automaticamente o estado e restaura no boot (com `ECHO_FULLSCREEN=0/1` tendo prioridade quando definida).
    - **Crash após o tutorial (`SIGSEGV` em `nvn::texture_lookup`, `addr=0x7f6600000000`):** `runtime/src/nnsdk/nvn/objects.h`, `executor.cpp` e `cmdbuf.cpp`. **Causa raiz:** `TextureViewDesc` ocupava **28 bytes** (`0x1C`), mas na ABI do NVN no Switch `NVNtextureView` tem **16 bytes** (`0x10`). Em `f_7102426eb0` (`count=8`), `views[0..7]` fica em `sp+0x68..0xE7` (stride `0x10`) logo abaixo de `colors[0..7]` (`sp+0xE8`). Quando `k=7`, `nvnTextureViewSetDefaults(sp+0xD8)` fazia `memset(28)`, zerando **todo** `colors[0]` e os **32 bits baixos** de `colors[1]` (`0x7fXX_YYYY_ZZZZ` → `0x7fXX_0000_0000`), além de sobrescrever a cauda de `views[k]` nas iterações anteriores. `TextureViewDesc` foi compactado para exatamente **16 bytes** (`static_assert(sizeof(TextureViewDesc) == 16)`), mantendo o guard seguro via `process_vm_readv` e logs diagnósticos em `cmdbuf.cpp`.
    - **Seletor de resolução de janela no menu ImGui (`F1`):** `runtime/src/nnsdk/nvn/menu.{h,cpp}` e `runtime/src/hle_nn_vi.c`. Adicionado combo **Window Resolution** na aba **Video** com presets `1280 x 720 (HD)`, `1920 x 1080 (Full HD)`, `2560 x 1440 (2K QHD)` e `3840 x 2160 (4K UHD)` (exibe `Custom` se redimensionada manualmente), persistido em `$NIER_DATA/echo_settings.ini` (`window_width` / `window_height`). Em modo janela redimensiona e centraliza imediatamente (com swapchain recriado automaticamente); em tela cheia borderless aplica ao sair do fullscreen.
    - **Desbloqueio de 60 FPS no menu ImGui (`F1`):** `runtime/src/nnsdk/nvn/menu.cpp`. Adicionado checkbox **Unlock 60 FPS (interval 1)** na aba **Video**, que cria/remove o flag ao vivo `$NIER_DATA/60fps` (forçando `present_interval = 1` em `window.cpp`). Validado em headless (45s sem crashes) e **confirmado funcionando 100% no desktop**.
    - **Documentação para release `v0.1.0`:** `README.md` reescrito com status atual, requisitos (`FFmpeg`, `Dear ImGui`, etc.), build Release, variáveis de ambiente, atalhos, menu ImGui (`F1`), suporte a mods LayeredFS e problemas conhecidos. Binário Release (`build/echo_recomp`, 562 MB) atualizado e verificado sem arquivos do jogo/saves rastreados no git.
    - **GUI de compilador (`tools/builder_gui.py`):** interface gráfica em Tkinter (stdlib, sem dependências Python extras) com tema escuro, validação automática de `game/{exefs/main,exefs/subsdk0,romfs}`, checagem de dependências (`--check` em CLI), checkboxes de pipeline (`setup.sh` + clone do ImGui, `gen.py` para `subsdk0`/`main`, `fix_jumptables.py`, CMake Release), log ao vivo, barra de progresso, botão de cancelar e botão **Launch Game**. Validado com `py_compile` e `--check`.
    - **Arquitetura `gamelib` + Launcher ImGui pré-boot (baseada no `LASRecomp`):** `runtime/src/gamelib.{h,c}`, `runtime/src/launcher.{h,cpp}`, `tools/gamelib_entry.c`, `runtime/src/main.c` e `CMakeLists.txt`. O código recompilado (`generated/*.c`) foi separado em uma biblioteca dinâmica **`libecho_game.so`** (`582 MB`, carregada via `dlopen` com `echo_game_tables()` e `ENABLE_EXPORTS TRUE` no executável host). O binário **`echo_recomp`** caiu de `562 MB` para **`5,6 MB`** (zero código do jogo dentro). Launcher redesenhado no estilo do `LASRecomp`: tela inicial com menu vertical (`PLAY`, `GAME FILES`, `SETTINGS`, `QUIT`) e indicador de status no canto inferior esquerdo, card **Set up your game files** com texto intuitivo, barra de progresso, botão **Set up & Play** e painel colapsável **Details & log**, além de tela **Settings** ligada às opções de `echo_settings.ini`. Validado em smoke test headless de 15s (`[gamelib] loaded ... (subsdk0=17773, main=398361 functions)`, `exit=124`, zero crashes).
    - **Empacotamento AppImage (`tools/linux/`):** criados `appimage.sh`, `AppRun`, `echo-recomp.desktop` e `echo-recomp.svg` (e adicionado `*.AppImage` ao `.gitignore`). Monta `build/dist/EchoRecomp.AppDir` (`161 MB`, com runtime `echo_recomp` + libs portáteis + scripts `tools/` + headers mínimos `runtime/src/{cpu,simd,gamelib}.h`, zero arquivos do jogo) e gera `EchoRecomp-<versão>-x86_64.AppImage` usando `APPIMAGE_EXTRACT_AND_RUN=1` quando `appimagetool` estiver presente.
    - **Correções no launcher para execução via AppImage:** `runtime/src/launcher.cpp`. Separado `tools_root` (suporta `usr/share/echo-recomp` read-only) de `work_root` gravável (`$NIER_DATA`), compilação direta de `libecho_game.so` via `clang`/`gcc` quando em AppImage (sem depender de CMake/SDL2/Vulkan-dev), substituição de caracteres não-ASCII (`—`/`·` → `-`/`|`, corrigindo `?` na fonte padrão do ImGui), limpeza do log ao iniciar novo build e abertura automática de **Details & log** em caso de erro.
    - **Fallback automático de `NIER_DATA` para XDG Data no Linux:** `runtime/src/main.c` e `README.md`. Migrado de `$XDG_CACHE_HOME/echo-recomp` (`~/.cache/echo-recomp`) para `$XDG_DATA_HOME/echo-recomp` (`~/.local/share/echo-recomp`), já que agora armazena `libecho_game.so`, `generated/`, `echo_settings.ini`, mods desabilitados e caches persistentes.
    - **Pacotes Python (`unicorn`, `capstone`, `lz4`) embutidos no AppImage:** `tools/linux/appimage.sh` e `runtime/src/launcher.cpp`. Copia `unicorn`, `capstone` e `lz4` de `.venv/lib/python*/site-packages` para `usr/share/echo-recomp/pylibs/` e passa `PYTHONPATH` ao chamar `gen.py` e `fix_jumptables.py`, corrigindo `ModuleNotFoundError: No module named 'unicorn'` ao compilar a partir do AppImage.
    - **Log persistente do launcher:** `runtime/src/launcher.cpp`. Salva automaticamente a saída completa do build em `$NIER_DATA/launcher.log` (`~/.local/share/echo-recomp/launcher.log`), espelha no `stderr` e exibe o caminho acima da caixa de log em **Details & log**.
    - **Headers completos + compilação paralela no AppImage:** `tools/linux/appimage.sh` e `runtime/src/launcher.cpp`. Passou a copiar todos os `runtime/src/*.h` (corrigindo `'simd_fp.h' file not found` ao compilar `main_1301.c` pelo AppImage) e compilação paralela dos objetos em `$NIER_DATA/obj/` com `xargs -P $(nproc)` antes de linkar `libecho_game.so`.
    - **Saves e mods em XDG Data + indicação de v1.0.1 no launcher:** `runtime/src/hle_nn_fs.c`, `runtime/src/launcher.cpp` e `README.md`. `saves/` e `mods/` agora usam `$NIER_DATA/saves` e `$NIER_DATA/mods` (`~/.local/share/echo-recomp/{saves,mods}`, mantendo `ECHO_MODS_DIR` com prioridade), e o launcher indica explicitamente **Final Fantasy Resonance v1.0.1** extraído (`exefs` e `romfs`).
    - **Pasta de instalação/dados customizável no launcher:** `runtime/src/main.c`, `runtime/src/launcher.cpp` e `README.md`. Adicionado seletor **Install / Data folder** na tela **Set up your game files**, salvo em `$XDG_CONFIG_HOME/echo-recomp/data_dir.txt` (`~/.config/echo-recomp/data_dir.txt`). Quando `NIER_DATA` não está definida, `main.c` lê esse caminho automaticamente antes do fallback XDG Data.
## Pendências / Problemas conhecidos (em ordem de prioridade)
1. **Triângulo rosa na lua (`f931_rt7.png` / `f4981_rt7.png`):**
   - Cobre o quadrante inferior direito do quad da lua (`vs=79f374e69d17a5fc`, `ps=b83955e541d018b5`).
2. **Jump tables restantes (160/5.937):**
   - `tools/fix_jumptables.py` resolveu **5.777/5.937 (97,3%)** dos sites `goto L_dispatch;`.
3. **Limpeza de logs temporários:**
   - `generated/main_100.c`, `generated/main_1867.c`, e logs `[movie]` de `runtime/src/hle_movie.c` quando concluído.

## Comandos úteis
Rodar no desktop salvando log:
```bash
cd /games/ffr-recomp/echo-recomp
./build/echo_recomp > /tmp/echo_desktop.log 2>&1
```
Compilar:
```bash
cmake --build /games/ffr-recomp/echo-recomp/build -j$(nproc)
```
Rodar headless com dump do frame in-game:
```bash
cd /games/ffr-recomp/echo-recomp
SDL_VIDEODRIVER=dummy NIER_DATA=/tmp/nvn_data ECHO_AUTO_INPUT=1 ECHO_DIAG_SKIP=1 ECHO_TRACE_FRAME=ingame timeout -k 3 75s ./build/echo_recomp > /tmp/echo_headless.log 2>&1
```
