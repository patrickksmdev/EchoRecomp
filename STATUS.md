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
     - 608/680 jump tables não resolvidas resolvidas (incluindo `0x7102abeb94` em `f_7102abeb68`, chamada por `f_7102abeb3c`).
     - 4.596 alvos externos adicionados: 687 funções *owner* com `switch (c->pc)` + labels exatos (reemitidas via `gen.py`) e 573 switches `L_dispatch:` atualizados em 257 arquivos.
     - Recompilado limpo (`247/247`) e validado em teste headless (75s sem `FATAL`/`unknown target`, passou por `save0:/GameSaveData0` e chegou ao frame 1687 com 718 draws).
5. **Logs temporários já revertidos:**
   - `generated/main_692.c` (`[cfs]`, `[sp1]`)
   - `generated/main_982.c` (`[dyn1]`, `[dyn2]`, `[dyn_cvar]`)
   - `generated/main_983.c` (`[dyn_hist]`)
   - `generated/main_1163.c` (`[exec #]`)
   - `runtime/src/nnsdk/nvn/executor.cpp` (`[font_atlas]`) — mantido `ECHO_TRACE_FRAME=ingame` com `diag_prev_.draws > 600`.

## Pendências / Problemas conhecidos (em ordem de prioridade)
1. **Crash ao entrar em batalha:**
   - Último log (`/tmp/echo_desktop.log`): `FATAL: rt_dispatch: unknown target 0x7104ae4090 (nnMain+0x5b4f30) lr=0x7104ae4290` (provável callback ou uma das 72 jump tables restantes).
2. **Jump tables restantes (72/680):**
   - `tools/fix_jumptables.py` resolveu 608/680 jump tables divididas em `generated/main_*.c` (eliminando 4.596 potenciais `rt_dispatch: unknown target`). Estender `tools/fix_jumptables.py` / `tools/gen.py` para os 72 casos restantes conforme aparecerem.
3. **Plano de fundo do menu inicial e cena de introdução pretos:**
   - A cena de introdução antes de pular fica preta e o fundo do menu inicial não aparece (apenas logo e cursor). Investigar (pode ser vídeo/cutscene em formato não decodificado ou composição para `1920x1080`).
4. **Áudio:** Ainda sem som.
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
