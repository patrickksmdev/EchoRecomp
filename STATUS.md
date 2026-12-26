# echo-recomp — STATUS

Atualizado em: 2026-12-25

## Visão geral
Recompilação estática x86-64 Linux de *Final Fantasy Resonance* (USA, Europe) `[0100606026F12000][v65536]`, Switch v1.0.1 (UE5).
- Diretório do projeto: `/games/ffr-recomp/echo-recomp`
- Binário host: `build/echo_recomp` (~5,6 MB, zero código do jogo)
- Biblioteca recompilada: `build/libecho_game.so` (ou `$NIER_DATA/libecho_game.so` no AppImage)
- **Regras:**
  - Nunca copiar/commitar arquivos do jogo (`/games/ffr-recomp/game`) no repositório.
  - Sempre commitar alterações concluídas e manter este `STATUS.md` atualizado.
  - **Nunca editar manualmente `generated/*.c` para fixes permanentes** — qualquer correção de jump table/hook/code-gen deve ir em `tools/` (`gen.py`, `fix_jumptables.py`, etc.) para que tanto a build local quanto o AppImage recebam o fix.

## Estado atual
- **Gameplay:** **Capítulo 1 concluído integralmente (incluindo todas as sidequests) sem bugs** no Linux x86-64 (Wayland / X11 + Vulkan).
- **Jump tables:** **`5.906 / 5.937 (99,5%)`** resolvidas via `tools/fix_jumptables.py` (apenas **31** restantes).
- **Performance e gráficos:** 60 FPS unlock (`present_interval = 1`), FSR 1 (`EASU + RCAS`, FP16/FP32) com toggle ao vivo `fsr_siempre`, slider `FSR Sharpness` (`fsr_sharpness`), suporte a swapchain `B8G8R8A8_UNORM` (X11/XWayland), pós-tonemap (`rt22` → `rt_ventana`) fiel ao Switch, e controle de resolução interna / supersampling nativo da UE5 (`render_scale`: `Auto`, `75%`–`200%`).
- **Build:** Compila limpo via `cmake --build /games/ffr-recomp/echo-recomp/build -j$(nproc)`.

## Principais marcos e correções

### Arquitetura, launcher e distribuição
- **`gamelib` + Launcher ImGui pré-boot:** código recompilado isolado em `libecho_game.so` (`dlopen` via `runtime/src/gamelib.c`). Quando ausente (ou com `--launcher`), abre o launcher/compilador ImGui (SDL2 + Vulkan) com build incremental (`generated_tmp/` + `cmp -s`), stamp `libecho_game.abi`, log em `$NIER_DATA/launcher.log`, pasta de dados customizável (`~/.config/echo-recomp/data_dir.txt`) e download sob demanda de Zig `0.17.0` portátil se não houver `clang`/`gcc` (SteamOS).
- **AppImage e CI:** `tools/linux/appimage.sh` + `.github/workflows/release.yml` (Ubuntu 24.04 / `clang-19`, `unicorn`/`capstone` embutidos, descompressor LZ4 pure-Python em `tools/nso.py`, preservação de `LD_LIBRARY_PATH` original) e manifesto `recomplauncher.json`.
- **Fallback XDG Data (`main.c`):** usa `$XDG_DATA_HOME/echo-recomp` (`~/.local/share/echo-recomp`) para `libecho_game.so`, `saves/`, `mods/`, caches e `echo_settings.ini`.
- **LayeredFS + Mini-UE4SS Mods (`hle_nn_fs.c`, `ue4ss_mini.c`):** suporte unificado em `$NIER_DATA/mods/` (ou `ECHO_MODS_DIR`) com merge de diretórios LayeredFS (`.pak`/`.ucas`/`.utoc`) e runtime genérico **mini-UE4SS (LuaJIT 2.1)** para mods Lua de PC e **MogHub**, ativado automaticamente (*lazy*) apenas quando há pelo menos um mod Lua habilitado (`enabled.txt` + `Scripts/main.lua`; `ECHO_UE4SS=0` força desligado). Toggle por mod salvo em `disabled_mods.txt`.
- **GUI auxiliar Tkinter:** `tools/builder_gui.py` (`--check`).
- **Licença:** projeto atualizado para `GPL-3.0-or-later`.

### CPU, OS HLE, áudio e vídeo
- **AAPCS64 `snprintf`/`sprintf`/`vsnprintf` (`hle_libc.c`):** corrigido `%f` lendo registradores FP ARM64 (corrigiu tela preta `1x1`, `Gamma 0.0` e `DynamicRes 0.0`).
- **Jump tables (`tools/fix_jumptables.py`):** resolvedor inter-funções cobrindo **5.906 / 5.937 (99,5%)** dos sites `goto L_dispatch;` (inclui `parse_ubfm_bound()`, preferência de `cmp+b.cond` sobre máscaras `and`/`ubfm`, janela ampliada, rastreio de `mov`, `ccmp (imm)` e fallback para chunk anterior).
- **Crash fixes HLE:** `__dynamic_cast` Itanium ABI (`hle_libc.c`), hash table O(1) para `rwlocks` (`hle_nn_os.c`), `nn::os::MultiWait` + estado em `ThreadType + 0x40`, `nn::oe::ExecuteProgram` para troca de idioma, `TextureViewDesc` compactado para 16 bytes (crash pós-tutorial), `SIGSEGV`/`SIGBUS`/`SIGABRT` crash handler e fechamento limpo (`Alt+F4`, `SDL_QUIT`, `SIGINT`/`SIGTERM`).
- **Áudio SDL2 (`nn::audio::AudioOut`):** saída 5.1 → stereo normalizada (`0.707f`), resampler e poll alinhados ao mixer de 5 ms da UE5.
- **Vibração / Rumble (`hle_nn_hid.c`):** `nn::hid::SendVibrationValue` encaminhado para `SDL_GameControllerRumble` (com throttle de 100 ms), habilitando vibração nativa do jogo e mods de force feedback (ex.: **MogHub Rumble**).
- **Mini-UE4SS LuaJIT & suporte ao MogHub (`ue4ss_mini.{h,c}`, `dispatch.c`, `main.c`):** integrado à `main` com `FindFirstOf`/`FindAllOf` (com cache de `UClass`), `StaticFindObject`, `StaticConstructObject`, `NotifyOnNewObject`, `IterateGameDirectories`, hooks Blueprint e `FUNC_Native` (com avaliação de parâmetros em `stack->Object` e preservação de `MostRecentPropertyAddress`), `UInterface`/`InterfaceProperty`, `SoftObjectProperty`/`SoftClassProperty`, `TextProperty` (`FText` `0x10`), `StructProperty`, `MapProperty`, `ArrayProperty` (`Inner` em `+0x78`, marshaling de tabelas Lua e realloc dinâmico de `TArray` em append), `UDataTable:ForEachRow`/`GetRowStruct`/`__len`, `RegisterKeyBind` (SDL), `SDL_GetKeyboardState` para `PlayerController:IsInputKeyDown`, validação de `UObject` via `GUObjectArray` (anti-crash pós-GC), UTF-8 → UTF-16 e shims genéricos LuaJIT/Linux (`table.pack`/`unpack`, `utf8`, `debug.getinfo`, `os.execute` `mkdir`, `io.open` para `Content/Paks`). Validado com **MogHub** (+ plugins `Bestiary`, `Display`, `Field Kit`, `Insight`, `Logbook`, `Rumble`, `Trainer`), `FFRBestiary`, `FFRPersonaBattle`, `CrimsonInkMenus`, `BetterEffectIcons` e `AreaItemLocator`.
- **Cutscenes VP9 (`hle_movie.c`):** FFmpeg (`AV_CODEC_ID_VP9` + `sws_scale` NV12, `FF_THREAD_SLICE`), sincronizado com `nn::oe::GetProgramTotalActiveTime`.

### NVN-over-Vulkan e gráficos
- **Swapchain / Fullscreen:** fix Wayland (`nvnWindowFinalize`), priorização de `R8G8B8A8_UNORM + SRGB_NONLINEAR_KHR` (cores corretas no KDE Wayland), fallback `B8G8R8A8_UNORM` no X11, fullscreen borderless (`F11` / `Alt+Enter`, `fullscreen=1` padrão) com resize dinâmico e seletor de resolução de janela (`720p`/`1080p`/`2K`/`4K`).
- **DepthReplacing / listras pretas (`program.cpp`, `executor.cpp`):** reescrita algébrica exata `(pdo * gl_FragCoord.w) * (1.0 / gl_FragCoord.w) -> pdo` mantendo `depth_func = EQUAL` puro (elimina listras e piscar preto no Bahamut, personagens e guarda).
- **Fogo (`program.cpp`):** `OpImageSampleImplicitLod` → `OpImageSampleExplicitLod ... Lod 0.0` (`sin_fix_fuego_lod`).
- **Mapa-múndi e texturas:** `overlay_hash()` completo (`<= 256 KB`), `drop_overlays()` em `cs 4a8fd44bc135f16a`, coerção `R8_UNORM -> R8_UINT` (sem quebrar plantas de Grandport), `barrier()` após `upload(*c.src)` em `copy_texture()`/`downsample()`, clamp `min_level = dl` (`skip_bc_garbage`), remoção do `partial_dst` upload (tiles/ilhas de Felicitas/Mitra), sync de `layer_proxy` em texturas 3D (espuma branca na costa) e `c1_allowed()` para compute shaders do Bahamut.
- **Pós-tonemap (`rt22` → `rt_ventana`):** confirmado resolvido pelo usuário (cores/contraste bem mais fiéis ao Switch original).
- **Consistência async/warm:** `AsyncJob` preserva `print[kStages]` e `spirv_identity()` roda após `patch_shader_spirv()`.
- **Resolução interna / supersampling (`tools/gen.py`, `dispatch.c`, `menu.{h,cpp}`):** 6 hooks `rt_hook` em `r.DynamicRes.{Min,Max}ScreenPercentage` e `r.ScreenPercentage` controlados por `ECHO_RENDER_SCALE` ou `render_scale` em `echo_settings.ini`. Validado em headless (`Auto` → `1384x780`, `100%` → `1728x972`, `133%` → `2300x1296`) e no desktop (`200%` → `3456x1944`).
- **QoL — Taxa de encontros aleatórios (`tools/gen.py`, `dispatch.c`, `menu.{h,cpp}`):** hook `rt_hook` em `0x71051ba56c` (`encounter_rate` / `ECHO_ENCOUNTER_RATE`) escalando o decremento de distância de `0%` (desativado) a `300%` em passos de `25%`, validado em jogo.
- **QoL — Memória de cursor em batalhas (`tools/gen.py`, `dispatch.c`, `menu.{h,cpp}`):** hooks `rt_hook` em `0x71052e1994`, `0x71052e1a60` e `0x71052e1d8c` (`cursor_memory` / `ECHO_CURSOR_MEMORY`) com cache estático `g_cursor_cache` no runtime espelhando `ListIndexMap` por `(unitId, depth, bUseItem, CommandId)` entre batalhas, validado em jogo.
- **QoL — Multiplicadores de EXP, Gil e Vision XP (`tools/gen.py`, `dispatch.c`, `menu.{h,cpp}`):** hooks `rt_hook` em `GetCurDifficultyExpRate` (`0x710529bd0c`), `GetCurDifficultyMoneyRate` (`0x710529bda0`) e `GetCurDifficultyMRPointRate` (`0x710529be34`) com sliders de `0%` a `300%` (passos de `25%`), env vars `ECHO_{EXP,GIL,VISION_XP}_RATE` e persistência em `echo_settings.ini`, validados em jogo.
- **Overlay `F1` (`menu.{h,cpp}`, `ui_theme.h`):** abas `Video`, `Audio`, `Gameplay` (encontros aleatórios, memória de cursor, EXP, Gil e Vision XP), `Fixes` e `Mods` (cards separados para `LayeredFS` e `UE4SS (Lua)` via `echo_fs_mod_kind()`), com botão `Restart`, tipografia sans-serif (`Noto Sans` / `Liberation Sans` / `DejaVu Sans`), toggle switches, badges `Restart`, keycaps no rodapé, borda arredondada no `ForegroundDrawList`, troca de aba sincronizada sem flash e `ECHO_VERSION` dinâmico.
- **Launcher UX e ícone de janela (`launcher.cpp`, `ui_theme.h`, `hle_nn_vi.c`, `CMakeLists.txt`):** emblema geométrico de cristal/eco dourado, badge de versão dinâmica via `git describe --tags --abbrev=0`, hierarquia `PLAY NOW` primário / `Rebuild Game` secundário quando já compilado, labels padronizados (`Browse...`), escala responsiva em janela maximizada, `Window Resolution` desabilitado contextualmente em fullscreen e ícone procedural 64×64 RGBA via `SDL_SetWindowIcon`.

### Histórico de releases
- `v0.1.0` – `v0.1.1`: README, `gamelib` + launcher ImGui, AppImage, XDG Data, RecompLauncher.
- `v0.2.0` – `v0.2.8`: mapa-múndi, árvores, espuma, build incremental, Wayland/X11, CI `clang-19`, fallback LZ4, caminhos com espaço, Zig portátil, `parse_ubfm_bound()`, fix `mv -f` no sync.
- `v0.3.0` – `v0.3.4`: fix `DepthReplacing` exato (listras/piscar), plantas de Grandport, preservação de `LD_LIBRARY_PATH`, tiles/ilhas de Felicitas/Mitra (`partial_dst`).
- `v0.4.0`: Capítulo 1 + sidequests sem bugs, jump tables 99,5%, pós-tonemap fiel ao Switch, resolução interna / supersampling (`render_scale`), FSR 1 (`fsr_siempre`, slider `FSR Sharpness`, `B8G8R8A8_UNORM`), menu `F1` repaginado no estilo `LASRecomp` com botão `Restart`, licença `GPL-3.0-or-later` e limpeza de logs temporários.
- `v0.4.1` → `main` (`e20c8c1`): runtime genérico **mini-UE4SS (LuaJIT 2.1)** com ativação *lazy* por padrão, suporte completo ao **MogHub** e plugins, vibração via `SDL_GameControllerRumble`, `DataTable` APIs, `TArray` realloc, validação `GUObjectArray` e shims genéricos LuaJIT/Linux.

## Pendências / Próximos passos
1. **Jump tables restantes (31 / 5.937):** deixadas para correção pontual (se algum `rt_dispatch: unknown target` ocorrer) ou análise CFG/Unicorn futura.
2. **Saída nativa `2560x1440` (acima de `1920x1080`):** investigado até `f_7104184270 -> f_7102f1a090 -> FNVNViewport::Resize (f_710244ab50) -> f_71024557d0`. A textura NVN (`flags 0x9`) aceita `2560x1440` sem crash, mas Slate/UI e viewport 3D continuam em `1920x1080` acima de `f_7102f1a090` (deixado para etapa futura).

## Comandos úteis
```bash
# Desktop salvando log
cd /games/ffr-recomp/echo-recomp
./build/echo_recomp > /tmp/echo.log 2>&1

# Compilar
cmake --build /games/ffr-recomp/echo-recomp/build -j$(nproc)

# Headless com dump do frame in-game
cd /games/ffr-recomp/echo-recomp
SDL_VIDEODRIVER=dummy NIER_DATA=/tmp/nvn_data ECHO_AUTO_INPUT=1 ECHO_DIAG_SKIP=1 ECHO_TRACE_FRAME=ingame timeout -k 3 75s ./build/echo_recomp > /tmp/echo_headless.log 2>&1
```
