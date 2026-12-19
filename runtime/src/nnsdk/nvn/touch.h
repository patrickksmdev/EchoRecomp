#pragma once
// Controles táctiles en pantalla, dibujados por Vulkan encima del frame del juego. El loader (android_main.cpp) decide
// cuándo se ven y mantiene sus botones/sticks en NnsdkInput; este módulo solo los pinta.

#include <vulkan/vulkan.h>

namespace nvn::touch {

// Se llama entre el blit del frame y el HUD, con la imagen en TRANSFER_DST_OPTIMAL. Deja la imagen otra vez en
// TRANSFER_DST_OPTIMAL para que el HUD y la barrera a PRESENT_SRC sigan funcionando igual. Si no hay controles visibles
// (mando físico conectado o panel del HUD abierto) no toca nada.
void record(VkCommandBuffer cmd, VkImage image, VkExtent2D extent, VkFormat format);
// Al recrear o soltar el swapchain: sus framebuffers dejan de valer.
void reset();

}  // namespace nvn::touch
