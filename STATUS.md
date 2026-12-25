# echo-recomp — STATUS

Atualizado em: 2026-12-24

## Visão geral
Recompilação estática x86-64 Linux de *Final Fantasy Resonance* (UE5 Switch v1.0.1).
- Diretório do projeto: `/games/ffr-recomp/echo-recomp`
- Binário: `/games/ffr-recomp/echo-recomp/build/echo_recomp`
- **Regras:**
  - Nunca copiar/commitar arquivos do jogo (`/games/ffr-recomp/game`) no repositório.
  - **Sempre commitar** as alterações concluídas e **sempre atualizar** este `STATUS.md`.
  - **Nunca editar manualmente arquivos C em `generated/` para fixes permanentes** — qualquer correção de jump table/code-gen deve ser feita nos scripts em `tools/` (`gen.py`, `fix_jumptables.py`, etc.) para que tanto a build local quanto o AppImage recebam o fix. (Logs temporários de diagnóstico são permitidos, desde que revertidos após o uso.)
- Diagnósticos headless usam `SDL_VIDEODRIVER=dummy`, `NIER_DATA=/tmp/nvn_data`, `ECHO_AUTO_INPUT=1`, `ECHO_DIAG_SKIP=1`, `ECHO_TRACE_FRAME=ingame`.

## Estado atual
- **Boot / Menu / In-game:** O jogo abre em janela no desktop (Wayland), passa pelo menu, pula a introdução, entra in-game com o personagem na tela rodando a **29.7 fps** (GPU 6.1 ms/frame, intervalo 2), permite andar pelo mapa sem crashes e a **UI já exibe os textos normalmente**.
- **Progresso de gameplay:** **Capítulo 1 concluído integralmente (incluindo todas as sidequests) sem bugs** no Linux x86-64 (Wayland / X11 + Vulkan).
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
    - **Persistência de `game_dir.txt` no launcher/AppImage:** `runtime/src/main.c` e `runtime/src/launcher.cpp`. Salva a pasta do jogo selecionada em `$NIER_DATA/game_dir.txt` ao clicar em **Set up & Play** ou **PLAY**, carrega automaticamente no boot quando não há argumento de linha de comando e abre o launcher caso `exefs/main` não seja encontrado (evitando `FATAL: cannot load NSO ../game/exefs/subsdk0` ao rodar o AppImage fora da pasta do projeto).
    - **GitHub Actions de release automático (`.github/workflows/release.yml`):** dispara em tags `v*` e `workflow_dispatch` em `ubuntu-22.04`, instala dependências, roda `tools/setup.sh`, clona Dear ImGui, instala `unicorn`/`capstone`/`lz4` no `.venv`, compila `echo_recomp` (`Release`), empacota `EchoRecomp-<versão>-x86_64.AppImage`, faz upload como artifact e anexa automaticamente na GitHub Release.
    - **Aviso de uso de IA no `README.md`:** adicionada nota informando que partes do projeto foram desenvolvidas com auxílio de ferramentas de IA.
    - **Suporte ao RecompLauncher (`recomplauncher.json`):** criado manifesto seguindo a spec `elripalda/RecompLauncher` (`format: 1`, input `game` do tipo `folder` para v1.0.1 extraído, `start` passando `{input:game}` e `config` apontando para `{local}/echo-recomp/echo_settings.ini`), anexado automaticamente no workflow `.github/workflows/release.yml` e documentado no `README.md`.
    - **Preparação para release `v0.1.1`:** atualizado `recomplauncher.json` (`EchoRecomp-v0.1.1-x86_64.AppImage`) e label do launcher (`v0.1.1`), com tag local `v0.1.1` criada.
    - **Mitigação de GPU hang (`AMDGPU MODE1 reset`) no mapa do mundo (`8e19bbd`):** `runtime/src/nnsdk/nvn/executor.cpp` e `vk.cpp`. Guard `absurd_draw()` para draws indiretos `!multi` com `args_host` mapeado + `VK_ERROR_DEVICE_LOST` em `vk_result_name()`.
    - **Coerção bit-exata em storage texel buffers (`4320b84`):** `runtime/src/nnsdk/nvn/executor.cpp` (`resolve_texel_buffer`). Trocado `if (resolved && !storage)` por `if (resolved)` para eliminar o mismatch de `VkBufferView` em buffers `R32_UINT`/`R32_SINT` (`formato 98`/`99`) escritos por shaders `%f32` como `FClearUAV` (`8e8f41ec14ed4ce2`).
    - **Causa raiz do acúmulo nos indirect draws do mapa do mundo (`2c91655`):** `runtime/src/nnsdk/nvn/executor.cpp`. Alterado `overlay_hash()` para usar `full_hash()` em overlays `<= 256 KB`. Validado no mapa do mundo (`/tmp/echo_worldmap_hashfix.log`): zero `indirecto GPU con argumentos imposibles`, zero `saltados` e tempo de GPU caiu de `45.3 ms` (`21.6 fps`) para `8.3 ms` (`51.3 fps`).
    - **Upload prévio de mips/regiões em `CopyTexture` (`868f49e`):** `runtime/src/nnsdk/nvn/executor.cpp` (`copy_texture`). Passou a subir `c.dst` antes quando `!gpu_written && storage` e a cópia for parcial ou em textura de cor com múltiplos mips.
    - **Fix definitivo do mapa do mundo (GPU `76.2 ms → 4.5 ms`, `13 → 59.8 fps`, terreno 100% corrigido e fim do `MODE1 reset`):** `runtime/src/nnsdk/nvn/executor.cpp`.
      - Adicionadas coerções bit-exatas de `VkBufferView` para texel buffers declarados como inteiros (`UNORM`/`SFLOAT` → `UINT`: `R8`, `R8G8`, `R8G8B8A8`, `R16`, `R16G16`, `R16G16B16A16`), eliminando os mismatches de `formato 9`, `37` e `76` em compute/vertex.
      - Log `[ind f...]` provou que a CPU sempre reescreve `[96, 0, ...]` na RAM entre frames, mas como os bytes da RAM continuavam idênticos ao frame anterior (o `OpAtomicIAdd` da GPU só altera o overlay), `overlay_unchanged()` mantinha o overlay velho vivo (`3072 → 18432 → 49152 → 70656`, 100% GPU). Adicionado `drop_overlays()` no `ImageBuffer` de `c2[0x120]` antes de `prepare_dispatch_overlays()` para `cs 4a8fd44bc135f16a`.
      - Validado em `/tmp/echo_wm_reset.log`: **`59.8 fps`**, `0` frames > 40 ms, GPU **`4.5 ms` (pior `5.0 ms`)**; terreno, estradas, vila, moinho, montanhas e personagem 100% fiéis ao Switch original.
    - **Reinterpretação inteira para texturas amostradas (`sampled_view()`):** `runtime/src/nnsdk/nvn/executor.cpp`.
      - Os 3 shaders de árvore (`392cef2e8844554a`, `88724aeb0c39631b`, `9c33168dd91cd326`) leem `fs_tex2_180` (`DBufferRenderMask` `BGRA8_UNORM` `0x9a`) via `OpImageFetch %u32x4`. `integer_bits_format()` só era aplicado em `storage_view()`, não em texturas amostradas.
      - Adicionado `sampled_view()` em graphics e compute (ativado em `/tmp/echo_wm_inttex.log` para `0x3f`, `0x1`, `0x25` e `0x9a` → vista `R32UI` `0xb`).
      - Ampliado o log `diag_miniatura` em `copy_texture()` para exibir níveis/regiões/flags e adicionado aviso caso `vkCmdBlitImage` seja chamado em formato comprimido.
      - Isolado **`392cef2e8844554a`** como o **único** shader das árvores distantes com manchas (os impostors `18` índices × `163` instâncias). Testado bias em `gl_FragDepth` (`× 0.99999964` + `EQUAL → LEQUAL`) → causou piscamento em reverse-Z, revertido.
      - Confirmado em `/tmp/echo_wm_copy2.log` que `CopyTexture` de `32x64 -> 128x256` (`0x44`, `0x48`, `0x4b`, mips `l0..l6 -> l2..l8`) usa `vkCmdCopyImage` válido (zero blits comprimidos).
    - **Barreira `TRANSFER_WRITE → TRANSFER_READ|WRITE` antes de `CopyTexture` / `Downsample`:** `runtime/src/nnsdk/nvn/executor.cpp`.
      - `/tmp/echo_wm_src.log` confirmou que `c.src` (`32x64`, `64x64`) tinha blocos BC3/BC5 válidos na RAM; a causa raiz das manchas rosa/roxo/ciano/branco nas árvores distantes era falta de barreira entre `upload(*c.src)` (`vkCmdCopyBufferToImage`) e `vkCmdCopyImage` / `vkCmdBlitImage`, causando *data race* de GPU na AMD RDNA3.
      - Adicionado `barrier();` após `upload(*c.src);` em `copy_texture()` e `downsample()`. Validado por screenshot do usuário: todas as manchas coloridas nas árvores distantes sumiram (agora verdes limpas).
    - **Fix final das árvores distantes e caverna (`skip_bc_garbage`):** `runtime/src/nnsdk/nvn/executor.cpp` (`copy_texture()`).
      - Com a barreira `aa917aa` garantindo `c.src` válido sem *data race*, reaplicado o descarte de upload de `c.dst` **somente** para texturas comprimidas (`dst_fmt->block > 1`) multi-mip cuja primeira `CopyTexture` começa em `dl > 0`, fixando `min_level = min_level_v1 = dl` (e reduzindo se `dl` menor for copiado depois).
      - Validado por screenshot (`media_1797788861553_f42822c3.jpg`): **todas as árvores** (próximas e pinheiros distantes), caverna, terreno, falésias, vila, moinho e personagem no mapa-múndi estão 100% limpos e fiéis ao Switch original!
    - **Revertido `sampled_view()` (`2b28ab6`):** `runtime/src/nnsdk/nvn/executor.cpp`.
      - Testar com `sin_imagen_bits` eliminou imediatamente o brilho laranja nos personagens e na porta do Castelo de Grandshelt (causado pela reinterpretação inteira de `0x3f`/`0x1`/`0x25` `390x5` em `sampled_view()`). Removido `sampled_view()`, mantendo `storage_view()`, a barreira `aa917aa` e o `skip_bc_garbage` `06c7846`.
    - **Fix final da espuma branca na costa (sync de `layer_proxy` de texturas 3D):** `runtime/src/nnsdk/nvn/executor.cpp` (`clear_texture()` e `dispatch()`).
      - Os 4 volumes 3D `32x32x32 0x29` de iluminação translúcida são limpos pelo compute shader `cs cad4324667a01828` (`dispatch 8 8 8`, `OpImageWrite`) — e potencialmente por `ClearTexture` — direto na textura 3D, sem atualizar `layer_proxies_[t]->tex.image`.
      - Com isso, os passes seguintes (`42ce840e669e685d` e `50fed508a48887d4`) desenhavam no proxy com `LOAD_OP_LOAD` + blend aditivo (`ONE + ONE`) e `copy_layers()` sobrescrevia a textura 3D com valores HDR acumulados infinitamente (saturando a espuma em `#FFFFFF` via `daa97725d78e0f20`).
      - Adicionada limpeza do `layer_proxy` em `clear_texture()` (`is_3d && level == 0`) e sync genérico `copy_layers(proxy, *b.tex, false)` em `dispatch()` após `vkCmdDispatch` para toda *storage image* 3D escrita com proxy ativo (sem hashes fixos). Validado pelo usuário: espuma branca **100% resolvida**.
    - **Preparação para release `v0.2.0`:** atualizado `recomplauncher.json` (`EchoRecomp-v0.2.0-x86_64.AppImage`) e label do launcher (`v0.2.0`), com tag local `v0.2.0` criada.
    - **Preparação para release `v0.2.1`:**
      - Stamp granular (`abi`, `gen`, `hdr`, `entry`) em `$NIER_DATA/libecho_game.abi` com prompt opcional de rebuild no launcher (mantendo `PLAY` liberado e a build local independente).
      - Rebuild incremental no AppImage: staging `generated_tmp/` com sync por `cmp -s` (recompila apenas os `.c` que mudaram) e limpeza seletiva de `obj/` (`gamelib_entry.c.o` quando só `entry` muda; tudo apenas quando `cpu.h`/`simd.h`/`simd_fp.h` mudam).
      - Padrão `fullscreen=1` (Borderless Fullscreen) em `menu.cpp` e `recomplauncher.json`.
      - Renomeado `Unlock 60 FPS (interval 1)` → `Unlock 60 FPS` no overlay `F1` e `README.md`.
      - Removido aviso do bug da lua (`README.md` / `STATUS.md`).
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.1-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.1`.
    - **Preparação para release `v0.2.2`:**
      - `tools/linux/AppRun`: define `SDL_VIDEODRIVER=wayland` automaticamente quando `WAYLAND_DISPLAY` está presente (e `SDL_VIDEODRIVER` não foi definido), evitando que o `libSDL2` do Ubuntu 24.04 caia para X11/XWayland com swapchain `BGRA8_SRGB` (tela preta).
      - `runtime/src/nnsdk/nvn/window.cpp`: fallback de formato de swapchain passou a preferir `VK_FORMAT_B8G8R8A8_UNORM` antes de `SRGB` quando `VK_FORMAT_R8G8B8A8_UNORM` não está disponível (X11).
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.2-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.2`.
    - **Preparação para release `v0.2.3`:**
      - CI (`release.yml`): compilação do AppImage no `ubuntu-24.04` atualizada para `clang-19`/`clang++-19` (corrigindo a tela preta do AppImage mantendo compatibilidade glibc 2.39), instalação de `appstream` e cache `actions/cache@v4` de `third_party/`.
      - `tools/setup.sh`: adicionado fallback automático para o espelho oficial do Eden no GitHub (`eden-emulator/mirror.git`) quando `git.eden-emu.dev` retorna `403`.
      - `tools/linux/appimage.sh` + `tools/linux/echo-recomp.appdata.xml`: alinhados nomes `.desktop`/`.appdata.xml` para `io.github.patrickksmdev.EchoRecomp`, eliminando warnings do `appimagetool`.
      - `runtime/src/nnsdk/nvn/executor.cpp`: corrigido warning `-Wdeprecated-volatile` no `crumb_map_`.
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.3-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.3`.
    - **Consistência de `patch_shader_spirv` / `spirv_identity` em pipelines async e warm (`executor.cpp`, `menu.cpp`):**
      - `AsyncJob` agora carrega `print[kStages]` para que `async_loop()` passe `job.print[s]` a `nvn::patch_shader_spirv(t, job.print[s])` (antes ia `print = 0`, pulando o patch de `0xb4f4b997dd5d15f5` em pipelines assíncronos).
      - `spirv_identity(t)` movido para **depois** de `patch_shader_spirv(...)` em `async_loop()` e `warm_up()`.
      - Pipelines com `depth_replacing` marcados com `recordable = false` para não gravar/recarregar versão sem patch no `pipelines_estado.bin`.
      - Tooltip de `sin_bias_fragdepth` em `menu.cpp` atualizado para indicar que o viés de shader recomenda reinício.
    - **Reinterpretação `R32UI` restrita a `0x9a` (`BGRA8_UNORM`) inteiro em draws (`executor.cpp`):**
      - `b4f4b997dd5d15f5` faz `OpImageFetch %u32x4` em `fs_tex2_1c8` (`DBufferRenderMask`, `0x9a`). Aplicada vista `0x0b` (`R32UI`) exclusivamente quando `b.r->is_integer && t->desc.format == 0x9a && !NVN_FLAG("sin_imagen_bits")`, evitando a regressão laranja do castelo causada por `0x3f`/`0x1`/`0x25` (`247f32b`).
    - **Preparação para release `v0.2.4`:**
      - `tools/nso.py`: `import lz4.block` passou a ser opcional com fallback para descompressor LZ4 block em Python puro (`_lz4_block_decompress`), validado byte a byte contra `lz4.block` em `subsdk0` (`0x66c000`) e `main` (`0x9b54000`). Corrige `ModuleNotFoundError: No module named 'lz4._version'` no Steam Deck quando a versão do Python do sistema difere da versão usada no build do AppImage.
      - `tools/linux/appimage.sh`: removido `lz4` da cópia para `usr/share/echo-recomp/pylibs` (mantendo apenas `unicorn` e `capstone`, que usam `ctypes` e são independentes da ABI do CPython).
      - `.github/workflows/release.yml`: removido `lz4` do `pip install` na `.venv` de empacotamento.
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.4-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.4`, com commit `e4d78a4` e tag `v0.2.4` enviados ao GitHub.
    - **Preparação para release `v0.2.5`:**
      - `runtime/src/launcher.cpp`: corrigido bug com caminhos contendo espaços (ex.: `Recomp Library`) na etapa de compilação de `libecho_game.so` (usando `ECHO_CC`, `ECHO_INC_DIR`, `ECHO_OBJ_DIR` exportados, `-I"$ECHO_INC_DIR"` com aspas e `printf '%s\0' ... | xargs -0 -n 1`).
      - `runtime/src/launcher.cpp`: adicionada mensagem de erro explícita quando nem `clang` nem `gcc` é encontrado no sistema (comum no SteamOS).
      - `README.md`: documentado suporte oficial atual apenas para *Final Fantasy Resonance* (USA, Europe) `[0100606026F12000][v65536]` (Switch v1.0.1).
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.5-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.5`.
    - **Preparação para release `v0.2.6`:**
      - `runtime/src/launcher.cpp`: adicionado download automático sob demanda do **Zig `0.17.0` portátil** (SHA-256 verificado) em `<wroot>/toolchain/zig-0.17.0` com wrapper `toolchain/zig-cc` quando nem `clang` nem `gcc` é encontrado no sistema — resolve a compilação de `libecho_game.so` no SteamOS/distros imutáveis sem `sudo` e sem aumentar o tamanho do AppImage.
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.6-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.6`.
    - **Crash na Resonance Skill do Guerreiro da Luz / Esper via AppImage (`rt_dispatch: unknown target 0x7106e1ca84`):**
      - `tools/fix_jumptables.py`: adicionado `parse_ubfm_bound()` em `find_bound()` para reconhecer limites de índice via `LSR` / `UBFX` (`UBFM` com `imms >= immr`).
      - **Causa raiz:** o fix anterior do Bahamut (`6736e3b`) só havia sido aplicado manualmente em `generated/main_1915.c` (que não é versionado no git). Ao gerar `libecho_game.so` pelo AppImage, `fix_jumptables.py` não resolvia `f_7106e1c970 -> f_7106e1c9d4` porque o limite do índice (`0..63`) vinha de `LSR w12, w13, #26` (`UBFM`).
      - Com `parse_ubfm_bound()`, `fix_jumptables.py` passou de `5.777/5.937` para **`5.790/5.937 (97,5%)`** (13 novas jump tables, 77 alvos externos), incluindo exatamente `['0x7106e1c9d4', '0x7106e1ca1c', '0x7106e1ca48', '0x7106e1ca84', '0x7106e1cacc']`. Como `compute_build_stamp()` já inclui `tools/fix_jumptables.py` no hash `gen=`, o launcher detectará automaticamente a atualização.
    - **Preparação para release `v0.2.7`:**
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.7-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.7`, com commit e tag `v0.2.7`.
    - **Bug crítico no sync incremental do launcher (`mv -f` apagando arquivos atualizados):**
      - `runtime/src/launcher.cpp`: no sync de `generated_tmp/` → `generated/`, o primeiro loop usava `mv -f "$f" "$dst"` (removendo o arquivo de `generated_tmp/`), e o segundo loop apagava qualquer `generated/*.c` que não existisse em `generated_tmp/` — deletando **todos os arquivos atualizados** (ex.: `updated=8 removed=8`, incluindo `main_1915.c`) e seus `.o`, fazendo `libecho_game.so` ser linkado sem eles.
      - Trocado `mv -f "$f" "$dst"` por `cp -f "$f" "$dst"` (mantendo `generated_tmp/` íntegro até o `rm -rf` final).
    - **Preparação para release `v0.2.8`:**
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.2.8-x86_64.AppImage`), label do launcher e `README.md` para `v0.2.8`, com commit e tag `v0.2.8`.
    - **Fix definitivo do piscar preto em personagens/monstros, listras horizontais e ataques (`program.cpp`, `executor.cpp`):**
      - Diagnóstico por downgrade/isolamento até `v0.1.1` (`932af2c`) e testes A/B em `nvn::patch_shader_spirv`: **não** era regressão dos fixes do mapa-múndi; o bug vinha do override `EQUAL -> LEQUAL`/`GEQUAL` em `b4f4b997dd5d15f5` (qualquer relaxamento de `EQUAL`, mesmo sem `OpFMul`, permite que geometria sobreposta sobrescreva o GBuffer e pisque partes em preto).
      - Os shaders `DepthReplacing` de prepass (`58542865a67c52f9`) e base pass (`b4f4b997dd5d15f5`) — além de variantes usadas em ataques/skills — calculam `gl_FragDepth` com ordens de operações diferentes (`NoContraction` já presente), divergindo por ±1 ULP em GPUs desktop.
      - Fix: removido o override `EQUAL -> LEQUAL` em `executor.cpp` (mantendo **`depth_func = EQUAL` puro**) e substituído o bias assimétrico `OpFMul` em `program.cpp` por **quantização simétrica** de `gl_FragDepth` (`(bits + 512u) & 0xFFFFFC00u`, grade de 1024 ULPs) em **todos** os fragment shaders `DepthReplacing` (guardado por `sin_bias_fragdepth`).
      - Validado in-game pelo usuário: listras horizontais, piscar preto em partes e personagens/monstros pretos durante ataques e na skill do Guerreiro da Luz **100% resolvidos**.
    - **Preparação para release `v0.3.0`:**
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.3.0-x86_64.AppImage`), label do launcher e `README.md` para `v0.3.0`, com commit e tag `v0.3.0`.
    - **Fix das plantas pretas e flores sumidas em Grandport (`runtime/src/nnsdk/nvn/executor.cpp`):**
      - Diagnóstico por bisect entre `v0.1.1` (`932af2c`) e `main`: `v0.1.1`, `2c91655` e `868f49e` normais; `dc3529b`, `v0.2.2` e `main` bugados.
      - Teste A/B em `dc3529b` via flags temporárias (`sin_drop_4a8` vs `sin_coerce_unorm`) isolou a **coerção de texel buffers `UNORM`/`16-bit SFLOAT` → `UINT`** em `texel_binding()` como causa raiz — o `drop_overlays()` de `cs 4a8fd44bc135f16a` (fix real do acúmulo de indirect draws no mapa-múndi) não afetou Grandport.
      - Revertida a coerção `UNORM`/`16-bit SFLOAT` → `UINT` em `texel_binding()` (mantendo `SINT`/`32-bit SFLOAT` → `UINT` e `drop_overlays` de `4a8fd44bc135f16a`, além dos fixes das árvores e espuma branca). Validado pelo usuário: plantas e flores em Grandport **corrigidas** sem quebrar o mapa-múndi.
    - **Fix definitivo (causa raiz exata) das listras no Bahamut, personagens, guarda do castelo e piscar preto (`program.cpp`, `menu.cpp`):**
      - Comparando o SPIR-V do prepass (`58542865a67c52f9`, bloco `%64`) com o do base pass (`b4f4b997dd5d15f5`, bloco `%176`), descobriu-se que o compilador do Switch **não simplificou** `(* w) * (1/w)` no prepass:
        - Prepass: `denom = (pdo * gl_FragCoord.w) * (1.0 / gl_FragCoord.w) + (1.0 / gl_FragCoord.w) * 1.0`
        - Base pass: `denom = pdo + (1.0 / gl_FragCoord.w) * 1.0`
      - Substituída a quantização simétrica (`256 ULPs`) em `nvn::patch_shader_spirv` (`runtime/src/nnsdk/nvn/program.cpp`) por uma reescrita algébrica exata `(pdo * gl_FragCoord.w) * (1.0 / gl_FragCoord.w) -> pdo` em fragment shaders `DepthReplacing` (guardada por `sin_bias_fragdepth`), mantendo `depth_func = EQUAL` puro sem grade nem bias.
      - Validado com `spirv-val --target-env vulkan1.1` no `58542865a67c52f9.spv` (`%532 -> %527` em `OpFAdd`) e **confirmado in-game pelo usuário**: zero listras (Bahamut, personagens, guarda do castelo), zero z-fighting e zero texturas piscando em preto!
      - Atualizada a descrição do toggle `sin_bias_fragdepth` na aba **Fixes** de `runtime/src/nnsdk/nvn/menu.cpp`.
    - **Preparação para release `v0.3.1`:**
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.3.1-x86_64.AppImage`), label do launcher e `README.md` para `v0.3.1`, com commit e tag `v0.3.1`.
    - **Preparação para release `v0.3.2`:**
      - `tools/linux/AppRun` + `runtime/src/launcher.cpp`: salvo `LD_LIBRARY_PATH` original em `ECHO_ORIG_LD_LIBRARY_PATH` e restaurado em `run_shell_stream()` (ou removido quando em AppImage) para evitar que ferramentas do host (ex.: `xz` no SteamOS exigindo `XZ_5.6.0`) carreguem bibliotecas antigas empacotadas no AppImage (`liblzma.so.5`).
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.3.2-x86_64.AppImage`), label do launcher e `README.md` para `v0.3.2`.
    - **Fix do tile de terreno/onda no mapa-múndi perto de Felicitas (regressão de `1ecdda2`, `executor.cpp`):**
      - Reproduzido ao caminhar de outra área até o litoral próximo de Felicitas: `v0.3.0` normal, `1ecdda2` bugado.
      - Isolado por flags por formato (`co_r8`, `co_rgba8`, `co_r16f`, `co_rest`): **`VK_FORMAT_R8_UNORM` (`9`) → `VK_FORMAT_R8_UINT`** corrige o mapa-múndi e **não** afeta as plantas/flores de Grandport.
      - Restaurada apenas a coerção `VK_FORMAT_R8_UNORM → VK_FORMAT_R8_UINT` em `texel_binding()` (`runtime/src/nnsdk/nvn/executor.cpp`), mantendo os demais `UNORM`/`16-bit SFLOAT` sem coerção.
    - **Preparação para release `v0.3.3`:**
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.3.3-x86_64.AppImage`), label do launcher e `README.md` para `v0.3.3`, com commit e tag `v0.3.3`.
    - **Fix definitivo dos tiles de terreno/heightmap corrompidos no mapa-múndi (Felicitas, Mitra, ilhas sumindo, `executor.cpp`):**
      - Bisect até `v0.1.1` (`932af2c`) e isolamento por flag (`sin_partial_upload`) identificaram a causa raiz exata no commit **`868f49e`**: em `copy_texture()`, o bloco `partial_dst` chamava `upload(*c.dst)` mesmo sem `had_texel_writes`, subindo lixo de memória reciclada do pool para tiles/atlas de heightmap não comprimidos ou com `dl == 0` (que `skip_bc_garbage` não cobria).
      - Removido o upload de `partial_dst` em `copy_texture()` (voltando a subir `c.dst` somente quando `had_texel_writes`), mantendo o `barrier()` após `upload(*c.src)` (`aa917aa`) e o clamp `min_level = dl` de `skip_bc_garbage` (`06c7846`) para as árvores.
      - Validado pelo usuário em **10–15** entradas/saídas seguidas de Mitra: zero glitches de terreno/ilhas e árvores limpas!
    - **Preparação para release `v0.3.4`:**
      - Atualizado `recomplauncher.json` (`EchoRecomp-v0.3.4-x86_64.AppImage`), label do launcher e `README.md` para `v0.3.4`, com commit e tag `v0.3.4`.
    - **Melhoria do resolvedor estático de jump tables (`tools/fix_jumptables.py`):**
      - Em `find_bound()`: passa a preferir `cmp`+`b.{hi,hs,ls,lo}` sobre máscaras largas `and`/`ubfm` (evitando falso `count=256` em `and #0xff; cmp #N; b.hi; and #0xff`), amplia a janela de busca de `cmp` antes de `b.cond` (`4 -> 15` instruções), rastreia `mov` (`orr`) no índice, reconhece `ccmp (imm)` e verifica o final do chunk anterior quando `b.cond` está próximo da entrada do chunk.
      - Em `resolve_jt_at()`: amplia a janela de `add/sub` antes de `br` (`10 -> 19` instruções) e busca `add/sub`/`ldr` no predecessor imediato quando o chunk contém apenas `br xN`.
      - Resultado: **`5.906 / 5.937 (99,5%)`** jump tables resolvidas (apenas **31** restantes; **116 novas** resolvidas e **256 alvos externos** em 46 owners / 60 callers / 41 arquivos).
## Pendências / Problemas conhecidos (em ordem de prioridade)
1. **Cores/contraste pós-tonemap entre `rt22` e `rt_ventana`:** mais quentes/escuras que no Switch original (swapchain/FSR confirmados corretos em `R8G8B8A8_UNORM` + `SRGB_NONLINEAR_KHR`).
3. **Jump tables restantes (31/5.937):**
   - `tools/fix_jumptables.py` resolveu **5.906/5.937 (99,5%)** dos sites `goto L_dispatch;`.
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
