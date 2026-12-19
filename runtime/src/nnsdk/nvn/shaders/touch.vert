#version 450
// Triángulo que cubre TODA la pantalla; el scissor limita el pase a la caja de cada control.
// p = (0,0), (2,0), (0,2) -> NDC = (-1,-1), (3,-1), (-1,3). La pantalla ve p en [0,1], así que la UV debe ser p tal cual:
// p=0 es arriba/izquierda y p=1 abajo/derecha, igual que el lienzo RGBA que sube la CPU (fila 0 arriba, sin voltear).
// Dividir p entre 2 hacía que solo se leyera la mitad de la textura; 1-p.y la invertía verticalmente.
layout(location = 0) out vec2 v_uv;

void main() {
    const vec2 p = vec2(float((gl_VertexIndex & 1) * 2), float((gl_VertexIndex >> 1) * 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
