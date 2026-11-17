#define NOMINMAX
#include <windows.h>
#include <wincodec.h>

#include "Render.h"
#include "Library.h"
#include "Nos.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <unordered_map>

namespace Render {
    namespace {
        struct Vec { float X, Y, Z; };
        struct Quat { float X, Y, Z, W; };

        struct Object {
            Vec Position{};
            Quat Rotation{0, 0, 0, 1};
            Vec Scale{1, 1, 1};
            std::vector<uint16_t> RotationTimes;
            std::vector<Quat> Rotations;
            uint32_t Texture = 0;
            int Group = -1;
        };

        struct Mesh {
            int LoopMs = 2000;
            std::vector<Vec> Positions;
            std::vector<std::pair<float, float>> Uvs;
            std::vector<std::vector<uint16_t>> Groups;
            std::vector<Object> Objects;
        };

        struct Track {
            std::vector<uint16_t> Times;
            std::vector<const uint8_t*> Values;
        };

        struct Part {
            uint8_t Type = 0;
            bool Additive = false;
            uint32_t Base = 0;
            Track Tracks[8];
        };

        constexpr uint8_t TrackOffsets[8] = {0x60, 0x6C, 0x78, 0x84, 0x90, 0x9C, 0xA8, 0xB4};
        constexpr uint8_t TrackSizes[8] = {16, 12, 12, 4, 4, 16, 12, 12};
        enum TrackIndex { Rotation = 0, Scale = 1, Position = 2, Colour = 3, Frames = 4, Spin = 5 };

        Nos::Archive Geometry;
        bool Opened = false;
        std::unordered_map<uint32_t, std::unique_ptr<Mesh>> Meshes;
        std::unordered_map<uint32_t, std::unique_ptr<Nos::Texture>> Textures;

        template <typename T>
        bool Get(const std::vector<uint8_t>& Data, size_t& At, T& Out) {
            if (At + sizeof(T) > Data.size()) return false;
            std::memcpy(&Out, Data.data() + At, sizeof(T));
            At += sizeof(T);
            return true;
        }

        bool GetQuat16(const std::vector<uint8_t>& Data, size_t& At, Quat& Out) {
            int16_t V[4];
            if (At + 8 > Data.size()) return false;
            std::memcpy(V, Data.data() + At, 8);
            At += 8;
            Out = {V[0] / 32767.0f, V[1] / 32767.0f, V[2] / 32767.0f, V[3] / 32767.0f};
            return true;
        }

        const Mesh* LoadMesh(uint32_t Id) {
            const auto Found = Meshes.find(Id);
            if (Found != Meshes.end()) return Found->second.get();
            auto Made = std::make_unique<Mesh>();
            std::vector<uint8_t> D;
            bool Ok = Geometry.Read(Id, D) && D.size() > 0x36;
            size_t At = 0x2A;
            uint16_t FrameCount = 0, Fps = 0, Count = 0;
            Ok = Ok && Get(D, At, FrameCount) && Get(D, At, Fps);
            At = 0x34;
            Ok = Ok && Get(D, At, Count);
            if (Ok && Fps) Made->LoopMs = std::clamp(FrameCount * 1000 / Fps, 200, 8000);
            for (uint16_t i = 0; Ok && i < Count; i++) {
                Vec V{};
                Ok = Get(D, At, V);
                Made->Positions.push_back(V);
            }
            for (uint16_t i = 0; Ok && i < Count; i++) {
                int16_t U = 0, V = 0;
                Ok = Get(D, At, U) && Get(D, At, V);
                Made->Uvs.emplace_back(U / 32767.0f, V / 32767.0f);
            }
            At += static_cast<size_t>(Count) * 3;
            uint16_t GroupCount = 0;
            Ok = Ok && Get(D, At, GroupCount);
            for (uint16_t g = 0; Ok && g < GroupCount; g++) {
                uint16_t N = 0;
                Ok = Get(D, At, N) && At + N * 2u <= D.size();
                if (!Ok) break;
                std::vector<uint16_t> Indices(N);
                std::memcpy(Indices.data(), D.data() + At, N * 2u);
                At += N * 2u;
                Made->Groups.push_back(std::move(Indices));
            }
            uint16_t ObjectCount = 0;
            Ok = Ok && Get(D, At, ObjectCount);
            for (uint16_t o = 0; Ok && o < ObjectCount; o++) {
                Object Obj;
                uint16_t N = 0;
                Ok = Get(D, At, Obj.Position) && GetQuat16(D, At, Obj.Rotation) && Get(D, At, Obj.Scale) && Get(D, At, N);
                At += N * 14u;
                Ok = Ok && Get(D, At, N);
                for (uint16_t k = 0; Ok && k < N; k++) {
                    uint16_t Time = 0;
                    Quat Q{};
                    Ok = Get(D, At, Time) && GetQuat16(D, At, Q);
                    Obj.RotationTimes.push_back(Time);
                    Obj.Rotations.push_back(Q);
                }
                Ok = Ok && Get(D, At, N);
                At += N * 14u;
                uint16_t TextureCount = 0;
                Ok = Ok && Get(D, At, TextureCount);
                if (Ok && TextureCount) {
                    Ok = Get(D, At, Obj.Texture);
                    At += (TextureCount - 1) * 4u;
                    uint8_t Flag = 0;
                    uint32_t Group = 0;
                    Ok = Ok && Get(D, At, Flag) && Get(D, At, Group);
                    Obj.Group = static_cast<int>(Group);
                } else {
                    At += 2;
                }
                Made->Objects.push_back(std::move(Obj));
            }
            if (!Ok) Made->Objects.clear();
            Mesh* Result = Made.get();
            Meshes[Id] = std::move(Made);
            return Result;
        }

        bool ParseEffect(const std::vector<uint8_t>& D, std::vector<Part>& Out) {
            if (D.size() < 0x18) return false;
            uint16_t Count = 0;
            std::memcpy(&Count, D.data() + 0x0C, 2);
            size_t At = 0x18 + static_cast<size_t>(Count) * 0xC0;
            if (At > D.size()) return false;
            for (uint16_t i = 0; i < Count; i++) {
                const size_t Head = 0x18 + static_cast<size_t>(i) * 0xC0;
                Part P;
                P.Type = D[Head + 8];
                P.Additive = D[Head + 0x0C] == 1;
                std::memcpy(&P.Base, D.data() + Head + 0x10, 4);
                for (int t = 0; t < 8; t++) {
                    const uint8_t N = D[Head + TrackOffsets[t]];
                    if (At + N * (2u + TrackSizes[t]) > D.size()) return false;
                    for (uint8_t k = 0; k < N; k++) {
                        uint16_t Time = 0;
                        std::memcpy(&Time, D.data() + At + k * 2, 2);
                        P.Tracks[t].Times.push_back(Time);
                    }
                    At += N * 2u;
                    for (uint8_t k = 0; k < N; k++) P.Tracks[t].Values.push_back(D.data() + At + k * TrackSizes[t]);
                    At += N * static_cast<size_t>(TrackSizes[t]);
                }
                Out.push_back(std::move(P));
            }
            return true;
        }

        Quat Slerp(Quat A, Quat B, float T) {
            float Dot = A.X * B.X + A.Y * B.Y + A.Z * B.Z + A.W * B.W;
            if (Dot < 0) {
                B = {-B.X, -B.Y, -B.Z, -B.W};
                Dot = -Dot;
            }
            float Wa = 1 - T, Wb = T;
            if (Dot < 0.9995f) {
                const float Theta = std::acos(Dot), S = std::sin(Theta);
                Wa = std::sin((1 - T) * Theta) / S;
                Wb = std::sin(T * Theta) / S;
            }
            return {A.X * Wa + B.X * Wb, A.Y * Wa + B.Y * Wb, A.Z * Wa + B.Z * Wb, A.W * Wa + B.W * Wb};
        }

        Vec Rotate(Quat Q, const Vec V) {
            const float N = std::sqrt(Q.X * Q.X + Q.Y * Q.Y + Q.Z * Q.Z + Q.W * Q.W);
            if (N <= 0) return V;
            const float X = -Q.X / N, Y = -Q.Y / N, Z = -Q.Z / N, W = Q.W / N;
            const float Tx = 2 * (Y * V.Z - Z * V.Y), Ty = 2 * (Z * V.X - X * V.Z), Tz = 2 * (X * V.Y - Y * V.X);
            return {V.X + W * Tx + (Y * Tz - Z * Ty), V.Y + W * Ty + (Z * Tx - X * Tz), V.Z + W * Tz + (X * Ty - Y * Tx)};
        }

        size_t KeyAt(const std::vector<uint16_t>& Times, float Ms, float& Blend) {
            Blend = 0;
            if (Times.size() < 2 || Ms <= Times.front()) return 0;
            if (Ms >= Times.back()) return Times.size() - 1;
            size_t i = 0;
            while (i + 1 < Times.size() && Times[i + 1] < Ms) i++;
            Blend = (Ms - Times[i]) / std::max(1.0f, static_cast<float>(Times[i + 1] - Times[i]));
            return i;
        }

        Quat TrackQuat(const Track& T, float Ms) {
            if (T.Values.empty()) return {0, 0, 0, 1};
            float Blend = 0;
            const size_t i = KeyAt(T.Times, Ms, Blend);
            Quat A{}, B{};
            std::memcpy(&A, T.Values[i], 16);
            if (Blend <= 0 || i + 1 >= T.Values.size()) return A;
            std::memcpy(&B, T.Values[i + 1], 16);
            return Slerp(A, B, Blend);
        }

        Vec TrackVec(const Track& T, float Ms, Vec Default) {
            if (T.Values.empty()) return Default;
            float Blend = 0;
            const size_t i = KeyAt(T.Times, Ms, Blend);
            Vec A{}, B{};
            std::memcpy(&A, T.Values[i], 12);
            if (Blend <= 0 || i + 1 >= T.Values.size()) return A;
            std::memcpy(&B, T.Values[i + 1], 12);
            return {A.X + (B.X - A.X) * Blend, A.Y + (B.Y - A.Y) * Blend, A.Z + (B.Z - A.Z) * Blend};
        }

        int FrameLoop(const Track& T) {
            if (T.Times.empty()) return 0;
            return T.Times.back() + (T.Times.size() > 1 ? T.Times[1] - T.Times[0] : 100);
        }

        bool DecodePng(const std::string& Path, Nos::Texture& Out) {
            std::ifstream File(Path, std::ios::binary);
            const std::vector<char> Bytes((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
            if (Bytes.empty()) return false;
            const HRESULT Init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            IWICImagingFactory* Factory = nullptr;
            IWICStream* Stream = nullptr;
            IWICBitmapDecoder* Decoder = nullptr;
            IWICBitmapFrameDecode* Frame = nullptr;
            IWICFormatConverter* Converter = nullptr;
            UINT W = 0, H = 0;
            bool Ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Factory)))
                && SUCCEEDED(Factory->CreateStream(&Stream))
                && SUCCEEDED(Stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(Bytes.data())), static_cast<DWORD>(Bytes.size())))
                && SUCCEEDED(Factory->CreateDecoderFromStream(Stream, nullptr, WICDecodeMetadataCacheOnLoad, &Decoder))
                && SUCCEEDED(Decoder->GetFrame(0, &Frame))
                && SUCCEEDED(Factory->CreateFormatConverter(&Converter))
                && SUCCEEDED(Converter->Initialize(Frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))
                && SUCCEEDED(Converter->GetSize(&W, &H)) && W && H && W <= 4096 && H <= 4096;
            if (Ok) {
                Out.Width = static_cast<uint16_t>(W);
                Out.Height = static_cast<uint16_t>(H);
                Out.Bgra.resize(static_cast<size_t>(W) * H * 4);
                Ok = SUCCEEDED(Converter->CopyPixels(nullptr, W * 4, static_cast<UINT>(Out.Bgra.size()), Out.Bgra.data()));
            }
            if (Converter) Converter->Release();
            if (Frame) Frame->Release();
            if (Decoder) Decoder->Release();
            if (Stream) Stream->Release();
            if (Factory) Factory->Release();
            if (SUCCEEDED(Init)) CoUninitialize();
            return Ok;
        }

        const Nos::Texture* LoadTexture(uint32_t Id, const Overrides& Replaced) {
            const auto Swap = Replaced.find(Id);
            const uint32_t Key = Swap != Replaced.end() ? Id ^ 0x80000000u : Id;
            const auto Found = Textures.find(Key);
            if (Found != Textures.end()) return Found->second.get();
            auto Made = std::make_unique<Nos::Texture>();
            const bool Ok = Swap != Replaced.end() ? DecodePng(Swap->second, *Made) : Library::ReadTexture(Id, *Made);
            if (!Ok) Made.reset();
            const Nos::Texture* Result = Made.get();
            Textures[Key] = std::move(Made);
            return Result;
        }

        struct Corner {
            float X, Y, Z, U, V;
        };
        struct Triangle {
            Corner C[3];
            const Nos::Texture* Image;
            uint8_t Tint[4];
            bool Additive;
            float Depth;
        };

        void Build(const std::vector<Part>& Parts, float Ms, const Overrides& Replaced, std::vector<Triangle>& Out) {
            Out.clear();
            for (const Part& P : Parts) {
                if (P.Type != 2 || (P.Base >> 16) != 0x4FB0) continue;
                const Mesh* M = LoadMesh(P.Base);
                if (!M || M->Objects.empty()) continue;
                if (P.Additive && M->Positions.size() <= 4) continue;
                const Quat Turn = TrackQuat(P.Tracks[Rotation], Ms);
                const Track& SpinTrack = P.Tracks[Spin];
                const float SpinMs = SpinTrack.Times.empty() ? 0 : std::fmod(Ms, SpinTrack.Times.back() + 1.0f);
                const Quat Spun = TrackQuat(SpinTrack, SpinMs);
                const Vec Size = TrackVec(P.Tracks[Scale], Ms, {1, 1, 1});
                const Vec Move = TrackVec(P.Tracks[Position], Ms, {0, 0, 0});
                uint8_t Tint[4] = {255, 255, 255, 255};
                if (const Track& C = P.Tracks[Colour]; !C.Values.empty()) {
                    const float ColourMs = C.Times.size() > 1 ? std::fmod(Ms, C.Times.back() + 1.0f) : 0;
                    float Blend = 0;
                    const size_t i = KeyAt(C.Times, ColourMs, Blend);
                    const uint8_t* A = C.Values[i];
                    const uint8_t* B = i + 1 < C.Values.size() ? C.Values[i + 1] : A;
                    for (int k = 0; k < 4; k++) Tint[k] = static_cast<uint8_t>(A[k] + (B[k] - A[k]) * Blend);
                }
                uint32_t FrameTexture = 0;
                if (const int Loop = FrameLoop(P.Tracks[Frames])) {
                    const float At = std::fmod(Ms, static_cast<float>(Loop));
                    size_t i = 0;
                    while (i + 1 < P.Tracks[Frames].Times.size() && P.Tracks[Frames].Times[i + 1] <= At) i++;
                    std::memcpy(&FrameTexture, P.Tracks[Frames].Values[i], 4);
                }
                for (const Object& O : M->Objects) {
                    if (O.Group < 0 || O.Group >= static_cast<int>(M->Groups.size())) continue;
                    const Nos::Texture* Image = LoadTexture(FrameTexture ? FrameTexture : O.Texture, Replaced);
                    if (!Image || !Image->Width || !Image->Height) continue;
                    Quat Own = O.Rotation;
                    if (!O.Rotations.empty()) {
                        const float Span = std::max(1.0f, static_cast<float>(O.RotationTimes.back()));
                        const float Phase = std::fmod(Ms / M->LoopMs, 1.0f) * Span;
                        float Blend = 0;
                        const size_t i = KeyAt(O.RotationTimes, Phase, Blend);
                        Own = i + 1 < O.Rotations.size() ? Slerp(O.Rotations[i], O.Rotations[i + 1], Blend) : O.Rotations[i];
                    }
                    const std::vector<uint16_t>& Indices = M->Groups[O.Group];
                    for (size_t t = 0; t + 2 < Indices.size(); t += 3) {
                        Triangle Tri{};
                        Tri.Image = Image;
                        Tri.Additive = P.Additive;
                        std::memcpy(Tri.Tint, Tint, 4);
                        bool Valid = true;
                        for (int c = 0; c < 3; c++) {
                            const uint16_t Index = Indices[t + c];
                            if (Index >= M->Positions.size()) {
                                Valid = false;
                                break;
                            }
                            Vec V = M->Positions[Index];
                            V = {V.X * O.Scale.X, V.Y * O.Scale.Y, V.Z * O.Scale.Z};
                            V = Rotate(Own, V);
                            V = {V.X + O.Position.X, V.Y + O.Position.Y, V.Z + O.Position.Z};
                            V = {V.X * Size.X, V.Y * Size.Y, V.Z * Size.Z};
                            V = Rotate(Spun, V);
                            V = Rotate(Turn, V);
                            V = {V.X + Move.X, V.Y + Move.Y, V.Z + Move.Z};
                            Tri.C[c] = {V.X, V.Y, V.Z, M->Uvs[Index].first, M->Uvs[Index].second};
                        }
                        if (!Valid) continue;
                        Tri.Depth = Tri.C[0].Z + Tri.C[1].Z + Tri.C[2].Z;
                        Out.push_back(Tri);
                    }
                }
            }
            std::ranges::sort(Out, [](const Triangle& A, const Triangle& B) {
                if (A.Additive != B.Additive) return B.Additive;
                return A.Depth > B.Depth;
            });
        }

        void Raster(const std::vector<Triangle>& Tris, Sheet& Out, int Left, int Top, int W, int H, float Scale, float Cx, float Cy) {
            for (const Triangle& T : Tris) {
                float Px[3], Py[3];
                for (int c = 0; c < 3; c++) {
                    Px[c] = Cx + T.C[c].X * Scale;
                    Py[c] = Cy - T.C[c].Y * Scale;
                }
                const float Den = (Py[1] - Py[2]) * (Px[0] - Px[2]) + (Px[2] - Px[1]) * (Py[0] - Py[2]);
                if (std::fabs(Den) < 1e-9f) continue;
                const int X0 = std::max(0, static_cast<int>(std::floor(std::min({Px[0], Px[1], Px[2]}))));
                const int X1 = std::min(W - 1, static_cast<int>(std::ceil(std::max({Px[0], Px[1], Px[2]}))));
                const int Y0 = std::max(0, static_cast<int>(std::floor(std::min({Py[0], Py[1], Py[2]}))));
                const int Y1 = std::min(H - 1, static_cast<int>(std::ceil(std::max({Py[0], Py[1], Py[2]}))));
                const Nos::Texture& Img = *T.Image;
                for (int Y = Y0; Y <= Y1; Y++) {
                    for (int X = X0; X <= X1; X++) {
                        const float Sx = X + 0.5f, Sy = Y + 0.5f;
                        const float W0 = ((Py[1] - Py[2]) * (Sx - Px[2]) + (Px[2] - Px[1]) * (Sy - Py[2])) / Den;
                        const float W1 = ((Py[2] - Py[0]) * (Sx - Px[2]) + (Px[0] - Px[2]) * (Sy - Py[2])) / Den;
                        const float W2 = 1 - W0 - W1;
                        if (W0 < 0 || W1 < 0 || W2 < 0) continue;
                        const float U = W0 * T.C[0].U + W1 * T.C[1].U + W2 * T.C[2].U;
                        const float V = W0 * T.C[0].V + W1 * T.C[1].V + W2 * T.C[2].V;
                        const int Tx = std::clamp(static_cast<int>(U * Img.Width), 0, Img.Width - 1);
                        const int Ty = std::clamp(static_cast<int>(V * Img.Height), 0, Img.Height - 1);
                        const uint8_t* S = Img.Bgra.data() + (static_cast<size_t>(Ty) * Img.Width + Tx) * 4;
                        const int A = S[3] * T.Tint[3] / 255;
                        if (!A) continue;
                        const int B = S[0] * T.Tint[0] / 255, G = S[1] * T.Tint[1] / 255, R = S[2] * T.Tint[2] / 255;
                        uint32_t& D = Out.Pixels[static_cast<size_t>(Top + Y) * Out.Width + Left + X];
                        const int Da = D >> 24, Dr = D >> 16 & 255, Dg = D >> 8 & 255, Db = D & 255;
                        if (T.Additive) {
                            const auto Add = [&](int Src, int Dst) { return std::min(255, Dst + Src * A / 255); };
                            const int Lit = std::max({R, G, B}) * A / 255;
                            D = static_cast<uint32_t>(std::max(Da, Lit)) << 24 | static_cast<uint32_t>(Add(R, Dr)) << 16 |
                                static_cast<uint32_t>(Add(G, Dg)) << 8 | static_cast<uint32_t>(Add(B, Db));
                            continue;
                        }
                        const int Oa = A + Da * (255 - A) / 255;
                        const auto Mix = [&](int Src, int Dst) { return Oa ? (Src * A + Dst * Da * (255 - A) / 255) / Oa : 0; };
                        D = static_cast<uint32_t>(Oa) << 24 | static_cast<uint32_t>(Mix(R, Dr)) << 16 |
                            static_cast<uint32_t>(Mix(G, Dg)) << 8 | static_cast<uint32_t>(Mix(B, Db));
                    }
                }
            }
        }

        uint32_t Crc(const uint8_t* Data, size_t Size, uint32_t Value = 0xFFFFFFFFu) {
            static uint32_t Table[256];
            static bool Ready = false;
            if (!Ready) {
                for (uint32_t i = 0; i < 256; i++) {
                    uint32_t C = i;
                    for (int k = 0; k < 8; k++) C = (C >> 1) ^ (0xEDB88320u & (0u - (C & 1u)));
                    Table[i] = C;
                }
                Ready = true;
            }
            for (size_t i = 0; i < Size; i++) Value = Table[(Value ^ Data[i]) & 255] ^ (Value >> 8);
            return Value;
        }

        void PutBig(std::vector<uint8_t>& Out, uint32_t Value) {
            for (int Shift = 24; Shift >= 0; Shift -= 8) Out.push_back(static_cast<uint8_t>(Value >> Shift));
        }

        void PutChunk(std::vector<uint8_t>& Out, const char* Type, const std::vector<uint8_t>& Data) {
            PutBig(Out, static_cast<uint32_t>(Data.size()));
            const size_t Start = Out.size();
            Out.insert(Out.end(), Type, Type + 4);
            Out.insert(Out.end(), Data.begin(), Data.end());
            PutBig(Out, Crc(Out.data() + Start, Out.size() - Start) ^ 0xFFFFFFFFu);
        }
    }

    bool Open() {
        if (Opened) return true;
        Opened = Geometry.Open(Nos::DataDirectory() + "NStgeData.NOS");
        return Opened;
    }

    void ForgetTextures() {
        Textures.clear();
    }

    int LoopMs(int Effect) {
        std::vector<uint8_t> Definition;
        std::vector<Part> Parts;
        if (!Open() || !Library::ReadEffect(Effect, Definition) || !ParseEffect(Definition, Parts)) return 2000;
        int Loop = 0;
        for (const Part& P : Parts) {
            if (P.Type != 2) continue;
            if (const Mesh* M = LoadMesh(P.Base)) {
                for (const Object& O : M->Objects) {
                    if (!O.Rotations.empty()) Loop = std::max(Loop, M->LoopMs);
                }
            }
            if (!Loop) Loop = std::max(Loop, FrameLoop(P.Tracks[Frames]));
        }
        return std::clamp(Loop ? Loop : 2000, 400, 4000);
    }

    bool Draw(int Effect, const Overrides& Replaced, Sheet& Out, int First, int Count, int Columns, int CellW, int CellH,
              int Loop, float Fill) {
        std::vector<uint8_t> Definition;
        std::vector<Part> Parts;
        if (!Open() || !Library::ReadEffect(Effect, Definition) || !ParseEffect(Definition, Parts) || Count <= 0) return false;
        std::vector<std::vector<Triangle>> Frames(Count);
        float MinX = 1e9f, MaxX = -1e9f, MinY = 1e9f, MaxY = -1e9f;
        for (int i = 0; i < Count; i++) {
            Build(Parts, static_cast<float>(Loop) * i / Count, Replaced, Frames[i]);
            for (const Triangle& T : Frames[i]) {
                for (const Corner& C : T.C) {
                    MinX = std::min(MinX, C.X);
                    MaxX = std::max(MaxX, C.X);
                    MinY = std::min(MinY, C.Y);
                    MaxY = std::max(MaxY, C.Y);
                }
            }
        }
        if (MaxX <= MinX || MaxY <= MinY) return false;
        {
            Sheet Scratch;
            const int W = CellW * 2, H = CellH * 2;
            Scratch.Reset(W, H);
            const float S0 = std::min(W / (MaxX - MinX), H / (MaxY - MinY));
            const float X0 = W / 2.0f - (MinX + MaxX) / 2 * S0, Y0 = H / 2.0f + (MinY + MaxY) / 2 * S0;
            for (const auto& Tris : Frames) Raster(Tris, Scratch, 0, 0, W, H, S0, X0, Y0);
            int L = W, R = -1, T = H, B = -1;
            for (int Y = 0; Y < H; Y++) {
                for (int X = 0; X < W; X++) {
                    if ((Scratch.Pixels[static_cast<size_t>(Y) * W + X] >> 24) < 48) continue;
                    L = std::min(L, X);
                    R = std::max(R, X);
                    T = std::min(T, Y);
                    B = std::max(B, Y);
                }
            }
            if (R >= L && B >= T) {
                MinX = (L - X0) / S0;
                MaxX = (R + 1 - X0) / S0;
                MaxY = (Y0 - T) / S0;
                MinY = (Y0 - B - 1) / S0;
            }
        }
        const float Scale = Fill * std::min(CellW / (MaxX - MinX), CellH / (MaxY - MinY));
        const float Cx = CellW / 2.0f - (MinX + MaxX) / 2 * Scale;
        const float Cy = CellH / 2.0f + (MinY + MaxY) / 2 * Scale;
        for (int i = 0; i < Count; i++) {
            const int Cell = First + i;
            const int Left = Cell % Columns * CellW, Top = Cell / Columns * CellH;
            if (Left + CellW > Out.Width || Top + CellH > Out.Height) break;
            Raster(Frames[i], Out, Left, Top, CellW, CellH, Scale, Cx, Cy);
        }
        return true;
    }

    std::vector<uint8_t> EncodePng(const Sheet& Image) {
        std::vector<uint8_t> Raw;
        Raw.reserve(static_cast<size_t>(Image.Height) * (Image.Width * 4 + 1));
        for (int Y = 0; Y < Image.Height; Y++) {
            Raw.push_back(0);
            for (int X = 0; X < Image.Width; X++) {
                const uint32_t P = Image.Pixels[static_cast<size_t>(Y) * Image.Width + X];
                Raw.push_back(static_cast<uint8_t>(P >> 16));
                Raw.push_back(static_cast<uint8_t>(P >> 8));
                Raw.push_back(static_cast<uint8_t>(P));
                Raw.push_back(static_cast<uint8_t>(P >> 24));
            }
        }
        std::vector<uint8_t> Z{0x78, 0x01};
        for (size_t At = 0;;) {
            const size_t Length = std::min<size_t>(65535, Raw.size() - At);
            const bool Last = At + Length >= Raw.size();
            Z.push_back(Last ? 1 : 0);
            Z.push_back(static_cast<uint8_t>(Length));
            Z.push_back(static_cast<uint8_t>(Length >> 8));
            Z.push_back(static_cast<uint8_t>(~Length));
            Z.push_back(static_cast<uint8_t>(~Length >> 8));
            Z.insert(Z.end(), Raw.begin() + static_cast<ptrdiff_t>(At), Raw.begin() + static_cast<ptrdiff_t>(At + Length));
            At += Length;
            if (Last) break;
        }
        uint32_t A = 1, B = 0;
        for (const uint8_t Byte : Raw) {
            A += Byte;
            if (A >= 65521) A -= 65521;
            B += A;
            if (B >= 65521) B -= 65521;
        }
        PutBig(Z, (B << 16) | A);
        std::vector<uint8_t> Out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        std::vector<uint8_t> Header;
        PutBig(Header, static_cast<uint32_t>(Image.Width));
        PutBig(Header, static_cast<uint32_t>(Image.Height));
        Header.insert(Header.end(), {8, 6, 0, 0, 0});
        PutChunk(Out, "IHDR", Header);
        PutChunk(Out, "IDAT", Z);
        PutChunk(Out, "IEND", {});
        return Out;
    }
}
