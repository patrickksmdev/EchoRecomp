#pragma once
// Lo que el loader le pasa a libnnsdk.so antes de arrancar el juego.

#include <stddef.h>
#include <stdint.h>

#include <atomic>

// Un dedo de la pantalla táctil tal como lo publica el loader; nn::hid lo copia en nn::hid::TouchState.
// attributes: bit 0 = Start (dedo nuevo), bit 1 = End (dedo levantado). Coordenadas ya en 1280x720.
struct NnsdkTouchPoint {
    std::atomic<uint32_t> attributes{0};
    std::atomic<int32_t> finger_id{-1};  // 0..15, -1 = libre
    std::atomic<int32_t> x{0}, y{0};
    std::atomic<int32_t> diameter_x{30}, diameter_y{30};
    std::atomic<int32_t> rotation_angle{0};
};

constexpr int kNnsdkTouchControlCount = 32;
// Copia en memoria de touch_layout.txt: el editor la actualiza mientras se arrastra y el presentador la lee sin tocar la
// SD en cada MOVE (eso era lo que hacía que el editor fuera a tirones). El archivo solo se escribe al soltar o con SAVE.
struct NnsdkLayoutSlot {
    std::atomic<float> x{-1.0f}, y{-1.0f}, scale{1.0f}, alpha{1.0f};
};

// Mando de la Flip, ya en términos de la Switch: lo escribe el loader con los eventos de Android y lo
// lee nn::hid (modo portátil).
struct NnsdkInput {
    std::atomic<uint64_t> buttons{0};  // bits de nn::hid::NpadButton (A 0, B 1, X 2, Y 3 …)
    std::atomic<int32_t> sticks[4] = {};  // izquierdo x, y; derecho x, y; -32767..32767, y positivo arriba
    // Pulsaciones recientes: siguen contando hasta latched_until_ns (CLOCK_MONOTONIC) aunque ya se hayan
    // soltado, para que un toque más corto que un frame no se pierda entre dos lecturas del juego.
    std::atomic<uint64_t> latched{0};
    std::atomic<int64_t> latched_until_ns{0};
    // En el otro sentido: la vibración que pide el juego (nn::hid::SendVibrationValue), ya reducida al único motor de
    // la consola (0 parado, 1..255 la amplitud del vibrador de Android). La escribe nn::hid y la aplica el loader, que
    // es quien tiene la actividad de Java (el vibrador no tiene API nativa). rumble_serial sube con cada cambio: el
    // hilo del loader duerme en él con futex.
    std::atomic<uint32_t> rumble{0};
    std::atomic<uint32_t> rumble_serial{0};
    // La pantalla táctil, para el panel del HUD (nvn/hud.cpp): el último toque de un dedo. Dónde se posó y por dónde va
    // (o dónde se levantó), en píxeles de la ventana: x en los 32 bits bajos, y en los altos. touch_state: 1 posado,
    // 0 levantado, 2 cancelado. touch_serial sube al posarse cada toque nuevo, después de escribir lo demás.
    std::atomic<uint64_t> touch_start{0}, touch_last{0};
    std::atomic<uint32_t> touch_state{0}, touch_serial{0};
    // El gesto de "atrás" del sistema desde el borde derecho de la pantalla (Android se queda con el toque y a la app le
    // llega la tecla BACK): abre o cierra el panel del HUD. En los 32 bits altos, el touch_serial del toque que lo hizo; en
    // los bajos, una cuenta que sube con cada gesto.
    std::atomic<uint64_t> hud_gesture{0};
    // Controles táctiles en pantalla (nvn/touch.cpp). El loader decide si se ven (sin mando físico), pulsa sus botones y
    // mueve sus sticks; el presentador los dibuja encima del frame. touch_controls_serial sube con cada cambio visual.
    std::atomic<uint32_t> touch_controls_visible{0};
    std::atomic<uint32_t> touch_controls_serial{0};
    std::atomic<uint64_t> touch_buttons{0};       // bits de NpadButton pulsados en pantalla
    std::atomic<int32_t> touch_sticks[4] = {};     // sticks virtuales, igual que sticks[], solo para dibujar
    // El loader no procesa los controles táctiles mientras el panel del HUD está abierto (lo escribe nvn/hud.cpp).
    std::atomic<uint32_t> hud_panel_open{0};
    // Editor de disposición desde el panel: el loader mueve/escala controles en vez de pulsarlos. La configuración viva
    // viaja por touch_layout_slots (memoria del proceso); <datos>/touch_layout.txt solo se escribe al soltar o con SAVE.
    std::atomic<uint32_t> touch_layout_edit{0};
    std::atomic<uint32_t> touch_layout_serial{0};
    // Seqlock para publicar LayoutConfig sin carreras: impar = escribiendo, par = estable. touch_layout_serial sube
    // después, para que el presentador sepa que hay una versión nueva que leer.
    std::atomic<uint32_t> touch_layout_shared_serial{0};
    NnsdkLayoutSlot touch_layout_slots[kNnsdkTouchControlCount];
    // Opacidad global y opacidad de cada control se leen aquí sin tocar el archivo (como x/y/escala).
    std::atomic<float> touch_global_alpha{1.0f};
    // Grupo elegido en el editor (-1 = ninguno) para resaltarlo y para los botones A-/A+. touch_controls_serial sube
    // cuando cambia, así que el overlay se redibuja sin esperar a un movimiento.
    std::atomic<int32_t> touch_selected_group{-1};
    // Resultado del último intento de guardar: 0 nada, 1 guardado, -1 error. El editor lo muestra en el botón SAVE
    // (SAVED / ERROR) para que no haya que adivinar si se escribió el archivo.
    std::atomic<int32_t> touch_layout_save_result{0};
    // El panel "Restablecer controles" sube este contador; el loader borra touch_layout.txt y vuelve a la disposición
    // de fábrica sin hace falta reiniciar la app.
    std::atomic<uint32_t> touch_layout_reset{0};
    // Botones de tamaño del panel: +1 agranda todos los controles un 10 %, -1 los encoge. El loader consume la suma.
    std::atomic<int32_t> touch_size_delta{0};
    // Botones de opacidad del panel: +1 hace todos los controles un 10 % más transparentes, -1 más opacos.
    std::atomic<int32_t> touch_alpha_delta{0};
    // Tamaño real del swapchain, publicado por el presentador. El loader hit-testea con estas medidas, no con las de
    // ANativeWindow: en algunos móviles (POCO X3 Pro) difieren y los controles salían desplazados.
    std::atomic<uint32_t> touch_view_width{0}, touch_view_height{0};
    // VkSurfaceTransformFlagBitsKHR del surface (bits de rotación): el loader convierte las coordenadas de Android
    // (espacio de pantalla) a las del buffer que dibuja el presentador.
    std::atomic<uint32_t> touch_view_rotation{0};
    // Pantalla táctil del juego (nn::hid::GetTouchScreenState), como en nx2androidX: los dedos que no caen en un
    // control ni en el HUD se publican aquí en coordenadas de la consola. hid_touch_serial sube con cada cambio.
    std::atomic<uint32_t> hid_touch_count{0};
    std::atomic<uint32_t> hid_touch_serial{0};
    NnsdkTouchPoint hid_touch_points[16];
};

// La ventana de Android: se destruye al irse la app a segundo plano (o al apagar la pantalla) y llega otra al volver.
// La escribe el loader (APP_CMD_TERM_WINDOW / INIT_WINDOW, serial + 1 en cada cambio); el presentador (window.cpp)
// deja de usar la vieja, crea la superficie y el swapchain en la nueva y apunta en done el serial que ya atendió.
struct NnsdkWindow {
    std::atomic<void*> window{nullptr};
    std::atomic<uint32_t> serial{0}, done{0};
};

struct NnsdkHost {
    // El juego exporta su propio allocator: lo que libnnsdk le devuelva y él libere va por aquí.
    void* (*game_malloc)(size_t);
    void (*game_free)(void*);
    void* (*game_new)(size_t);    // operator new del juego (_Znwm)
    void (*game_delete)(void*);   // operator delete del juego (_ZdlPv)
    void* (*game_aligned_alloc)(size_t, size_t);  // aligned_alloc del juego (puede faltar)
    // Se llama al principio de cada hilo que crea nn::os.
    void (*thread_start)();
    // La plantilla del TLS del juego (thread_local), de __nnmusl_init_dso: ver loader/tls.h.
    void (*tls_template)(const void* image, size_t image_size, size_t total_size, size_t align);
    // Stub con nombre que registra sus llamadas y devuelve ret (funciones NVN sin implementar).
    void* (*make_stub)(const char* name, uint64_t ret);
    // ANativeWindow* de la APK; nullptr si se corre desde la terminal.
    void* native_window;
    // Estado del mando (nullptr en la terminal: no hay mando conectado).
    NnsdkInput* input;
    // La ventana actual (nullptr en la terminal: la de native_window no cambia).
    NnsdkWindow* window_state;
    // DEPURACIÓN: el próximo acceso a la página de addr se registra (pc, lr, backtrace) y se deja pasar.
    void (*watch_writes)(uint64_t addr);
    // Dónde quedó main (base y tamaño): para leer y tocar datos del juego por su offset (ver window.cpp, MaxFps).
    const uint8_t* main_base;
    size_t main_size;
    // nn::ro: carga un NRO desde su imagen (relocado contra main y libnnsdk, con sus constructores corridos) y
    // busca sus exports. nullptr / 0 si falla.
    void* (*load_nro)(const void* image, size_t size);
    uint64_t (*nro_symbol)(const void* module, const char* name);
};

extern "C" void nnsdk_attach(const NnsdkHost* host);
