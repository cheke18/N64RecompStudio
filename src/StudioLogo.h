// Logo del programa (recurso IDR_STUDIO_LOGO) como texturas de Direct3D 11 para ImGui
#pragma once

struct ID3D11Device;
struct ID3D11ShaderResourceView;

struct StudioLogo
{
    ID3D11ShaderResourceView* full = nullptr;    // emblema y texto, sin el margen sobrante
    ID3D11ShaderResourceView* emblem = nullptr;  // solo el emblema, para el encabezado
    float fullAspect = 1.0f;                     // ancho / alto de `full`
};

// Devuelve false si no se pudo decodificar; la interfaz funciona igual sin logo
bool loadStudioLogo(ID3D11Device* device, StudioLogo& logo);
void releaseStudioLogo(StudioLogo& logo);

// Una imagen cuadrada de disco (logo de un juego) reducida a `height` pixeles; nullptr si no se puede leer
ID3D11ShaderResourceView* loadImageTexture(ID3D11Device* device, const wchar_t* path, unsigned height);
