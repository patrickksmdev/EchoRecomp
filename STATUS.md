# echo-recomp — STATUS

Atualizado em: 2026-12-19

## Visão geral
Recompilação estática x86-64 Linux de *Final Fantasy Resonance* (UE5 Switch v1.0.1).
- Diretório do projeto: `/games/ffr-recomp/echo-recomp`
- Binário: `/games/ffr-recomp/echo-recomp/build/echo_recomp`
- **Regra:** nunca copiar/commitar arquivos do jogo (`/games/ffr-recomp/game`) no repositório.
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

   - **Crash de batalha (`too many guest rwlocks`):** `runtime/src/hle_nn_os.c` — `FinalizeReaderWriterLock` era no-op e `g_rwlocks` era um array linear de 32.768 entradas. Migrado para hash table O(1) de 131.072 entradas com tombstone e `pthread_rwlock_destroy` (mesmo padrão de `g_mutexes`).
   - **Áudio SDL2 (`nn::audio::AudioOut`):** `runtime/src/hle_nn_os.c` — backend SDL2 por handle (`GuestAudioOut[8]`), preservando `ev_addr` em reabertura, *downmix* automático 5.1 (6 ch) → stereo (2 ch) e thread de refill a cada 4 ms.
   - **Load Save (`__dynamic_cast`):** `runtime/src/hle_libc.c` — implementado `__dynamic_cast` compatível com Itanium C++ ABI (`__si_class_type_info` e `__vmi_class_type_info`). Corrige `SIGSEGV` em `addr=NULL` dentro de `f_71069c1e48` (`main_1825.c:27810`).
## Pendências / Problemas conhecidos (em ordem de prioridade)
1. **Validar áudio no desktop** (backend SDL2 `AudioOut` implementado e enviando buffers PCM 48kHz stereo).
2. **Crash ao dar load no save** (`Continue` direto funciona) — capturar log ao reproduzir no desktop.
3. **Plano de fundo do menu inicial e cena de introdução pretos:**
   - Causa já identificada em `runtime/src/dispatch.c:116-137`: `movie::Decoder` (`subsdk0`) está stubado retornando erro (`1`) para evitar crash no Stagefright/Android. Investigar formato dos vídeos do jogo e decodificação.
4. **Jump tables restantes (160/5.937):**
   - `tools/fix_jumptables.py` resolveu **5.777/5.937 (97,3%)** dos sites `goto L_dispatch;`. Caso algum novo `unknown target` apareça, estender `tools/fix_jumptables.py` / `tools/gen.py`.
5. **Limpeza de logs temporários ainda presentes:**
   - `generated/main_100.c`: `[ft_face]`, `[shape_in]`, `[shape_out]`, `[ft_load]`, `[ft_render]`
   - `generated/main_1867.c`: `[tt84_1..3]`, `[fdef]`, `[fdef2]`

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
