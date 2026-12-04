// Not secure: std::mt19937 is not a cryptographic RNG. For learning/benchmarking only.
//
// Build: g++ -O2 -std=c++17 toy_kyber.cpp -o toy_kyber

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>
#include <x86intrin.h>   // __rdtsc

namespace {

// ---- parameters -------------------------------------------------------------
constexpr int N       = 256;    // polynomial length
constexpr int Q       = 3329;   // prime modulus
constexpr int RANK    = 2;      // module rank (polys per vector)
constexpr int ETA     = 2;      // noise lies in [-ETA, ETA]
constexpr int ROOT    = 17;     // primitive 256th root of unity mod Q
constexpr int INV_128 = 3303;   // 128^{-1} mod Q
constexpr int MSG_LEN = N / 8;  // 32 bytes, one bit per coefficient

using Poly    = std::vector<int>;
using PolyVec = std::vector<Poly>;
using Matrix  = std::vector<PolyVec>;

std::mt19937 rng(1);

// ---- modular helpers --------------------------------------------------------
inline int wrap(long long x)
{
    int r = static_cast<int>(x % Q);
    return r < 0 ? r + Q : r;
}

inline int mod_add(int a, int b)
{
    int s = a + b;
    return s >= Q ? s - Q : s;
}

inline int mod_sub(int a, int b)
{
    int d = a - b;
    return d < 0 ? d + Q : d;
}

int mod_pow(long long base, int exp)
{
    long long acc = 1;
    base %= Q;
    while (exp > 0)
    {
        if (exp & 1) acc = acc * base % Q;
        base = base * base % Q;
        exp >>= 1;
    }
    return static_cast<int>(acc);
}

int reverse_low7(int x)
{
    int out = 0;
    for (int b = 0; b < 7; b++)
        if (x & (1 << b)) out |= 1 << (6 - b);
    return out;
}

// ---- NTT --------------------------------------------------------------------
struct NttConstants
{
    int twiddle[128];       // zeta^{brv(i)}
    int pair_root[128];     // zeta^{2*brv(i)+1}, used for the degree-2 base multiplication

    NttConstants()
    {
        for (int i = 0; i < 128; i++)
        {
            int e = reverse_low7(i);
            twiddle[i]   = mod_pow(ROOT, e);
            pair_root[i] = mod_pow(ROOT, 2 * e + 1);
        }
    }
};

const NttConstants K_NTT;   // built once at startup

void forward_ntt(Poly& p)
{
    int k = 1;
    for (int len = 128; len >= 2; len >>= 1)
        for (int start = 0; start < N; start += 2 * len)
        {
            const long long w = K_NTT.twiddle[k++];
            for (int j = start; j < start + len; j++)
            {
                int t = static_cast<int>(w * p[j + len] % Q);
                p[j + len] = mod_sub(p[j], t);
                p[j]       = mod_add(p[j], t);
            }
        }
}

void inverse_ntt(Poly& p)
{
    int k = 127;
    for (int len = 2; len <= 128; len <<= 1)
        for (int start = 0; start < N; start += 2 * len)
        {
            const long long w = K_NTT.twiddle[k--];
            for (int j = start; j < start + len; j++)
            {
                int a = p[j];
                int b = p[j + len];
                p[j]       = mod_add(a, b);
                p[j + len] = static_cast<int>(w * mod_sub(b, a) % Q);
            }
        }
    for (int& c : p)
        c = static_cast<int>(static_cast<long long>(c) * INV_128 % Q);
}

// Product in Z_q[X]/(X^256+1): go to NTT domain, multiply 128 degree-1 pairs, come back.
Poly poly_mul(const Poly& a, const Poly& b)
{
    Poly fa = a, fb = b, out(N);
    forward_ntt(fa);
    forward_ntt(fb);

    for (int i = 0; i < 128; i++)
    {
        const long long a0 = fa[2 * i], a1 = fa[2 * i + 1];
        const long long b0 = fb[2 * i], b1 = fb[2 * i + 1];
        const long long g  = K_NTT.pair_root[i];

        out[2 * i]     = static_cast<int>((a0 * b0 + (a1 * b1 % Q) * g) % Q);
        out[2 * i + 1] = static_cast<int>((a0 * b1 + a1 * b0) % Q);
    }

    inverse_ntt(out);
    return out;
}

// Slow O(n^2) reference used only to validate poly_mul.
Poly poly_mul_naive(const Poly& a, const Poly& b)
{
    std::vector<long long> tmp(N, 0);
    for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++)
        {
            long long prod = static_cast<long long>(a[i]) * b[j];
            int pos = i + j;
            if (pos < N) tmp[pos] += prod;
            else         tmp[pos - N] -= prod;   // X^256 = -1
        }

    Poly out(N);
    std::transform(tmp.begin(), tmp.end(), out.begin(), [](long long v) { return wrap(v); });
    return out;
}

Poly poly_add(const Poly& a, const Poly& b)
{
    Poly out(N);
    for (int i = 0; i < N; i++)
        out[i] = mod_add(a[i], b[i]);
    return out;
}

// sum_i a[i] * b[i]
Poly inner_product(const PolyVec& a, const PolyVec& b)
{
    Poly acc(N, 0);
    for (int i = 0; i < RANK; i++)
        acc = poly_add(acc, poly_mul(a[i], b[i]));
    return acc;
}

// ---- sampling ---------------------------------------------------------------
Poly random_uniform_poly()
{
    Poly p(N);
    for (int& c : p)
        c = static_cast<int>(rng() % Q);
    return p;
}

// Centered binomial distribution: sum of ETA coin differences.
Poly random_small_poly()
{
    Poly p(N);
    for (int& c : p)
    {
        int s = 0;
        for (int t = 0; t < ETA; t++)
        {
            int heads = rng() & 1;
            int tails = rng() & 1;
            s += heads - tails;
        }
        c = wrap(s);
    }
    return p;
}

// ---- the scheme -------------------------------------------------------------
struct KeyPair
{
    Matrix A;        // public matrix
    PolyVec t;       // public vector  t = A*s + e
    PolyVec s;       // secret vector
};

struct Ciphertext
{
    PolyVec u;
    Poly    v;
};

KeyPair make_keypair()
{
    KeyPair kp;
    kp.A.assign(RANK, PolyVec(RANK));
    kp.t.assign(RANK, Poly());
    kp.s.assign(RANK, Poly());

    for (auto& row : kp.A)
        for (auto& entry : row)
            entry = random_uniform_poly();

    for (auto& si : kp.s)
        si = random_small_poly();

    for (int i = 0; i < RANK; i++)
        kp.t[i] = poly_add(inner_product(kp.A[i], kp.s), random_small_poly());

    return kp;
}

Ciphertext encrypt(const KeyPair& kp, const uint8_t msg[MSG_LEN])
{
    PolyVec r(RANK);
    for (auto& ri : r)
        ri = random_small_poly();

    Ciphertext ct;
    ct.u.resize(RANK);

    // u = A^T r + e1
    for (int col = 0; col < RANK; col++)
    {
        PolyVec column(RANK);
        for (int row = 0; row < RANK; row++)
            column[row] = kp.A[row][col];
        ct.u[col] = poly_add(inner_product(column, r), random_small_poly());
    }

    // v = t . r + e2 + encode(msg)
    ct.v = poly_add(inner_product(kp.t, r), random_small_poly());
    for (int i = 0; i < N; i++)
    {
        bool bit = (msg[i / 8] >> (i % 8)) & 1;
        if (bit)
            ct.v[i] = mod_add(ct.v[i], Q / 2);
    }
    return ct;
}

void decrypt(const KeyPair& kp, const Ciphertext& ct, uint8_t out[MSG_LEN])
{
    Poly su = inner_product(kp.s, ct.u);
    std::fill(out, out + MSG_LEN, 0);

    for (int i = 0; i < N; i++)
    {
        int x = mod_sub(ct.v[i], su[i]);   // ~ bit*(Q/2) + small error
        if (x > Q / 4 && x < 3 * Q / 4)
            out[i / 8] |= static_cast<uint8_t>(1u << (i % 8));
    }
}

// ---- benchmarking -----------------------------------------------------------
template <class F>
uint64_t median_cycles(F&& f, int reps = 101)
{
    std::vector<uint64_t> samples;
    samples.reserve(reps);
    for (int i = 0; i < reps; i++)
    {
        uint64_t t0 = __rdtsc();
        f();
        samples.push_back(__rdtsc() - t0);
    }
    std::nth_element(samples.begin(), samples.begin() + reps / 2, samples.end());
    return samples[reps / 2];
}

void print_row(const char* label, uint64_t cycles)
{
    std::cout << label << cycles << "\t" << static_cast<double>(cycles) / MSG_LEN << "\n";
}

}  // namespace

int main()
{
    // 1) sanity-check the NTT multiplication
    bool ntt_ok = true;
    for (int trial = 0; trial < 100 && ntt_ok; trial++)
    {
        Poly a = random_uniform_poly();
        Poly b = random_uniform_poly();
        ntt_ok = (poly_mul(a, b) == poly_mul_naive(a, b));
    }
    std::cout << "NTT mul == schoolbook mul: " << (ntt_ok ? "YES" : "NO") << "\n";

    // 2) round-trip a message
    uint8_t message[MSG_LEN] = {0};
    std::memcpy(message, "Hello Kyber! 32-byte message :)", MSG_LEN - 1);
    uint8_t recovered[MSG_LEN] = {0};

    KeyPair keys = make_keypair();
    Ciphertext ct = encrypt(keys, message);
    decrypt(keys, ct, recovered);

    std::cout << "Decrypted: " << reinterpret_cast<const char*>(recovered) << "\n";
    std::cout << (std::equal(message, message + MSG_LEN, recovered) ? "SUCCESS" : "FAILURE") << "\n\n";

    // 3) timings
    uint64_t keygen_c = median_cycles([&] { keys = make_keypair(); });
    ct = encrypt(keys, message);
    uint64_t enc_c = median_cycles([&] { ct = encrypt(keys, message); });
    uint64_t dec_c = median_cycles([&] { decrypt(keys, ct, recovered); });

    std::cout << "            cycles      cycles/byte (32-byte msg)\n";
    print_row("keygen : ", keygen_c);
    print_row("encrypt: ", enc_c);
    print_row("decrypt: ", dec_c);
    return 0;
}
