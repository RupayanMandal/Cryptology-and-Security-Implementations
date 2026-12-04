// g++ -O2 -std=c++17 Dilithium.cpp -o Dilithium

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>
#include <x86intrin.h>

const int N = 256;
const int Q = 8380417;
const int K = 4, L = 4;
const int ETA = 2;
const int TAU = 39;
const int BETA = TAU * ETA;
const int G1 = 1 << 17;
const int G2 = (Q - 1) / 88;

typedef std::vector<int> poly;
typedef std::vector<poly> vec;

std::mt19937 rng(1);

int modq(long long a) {
    a %= Q;
    if (a < 0) a += Q;
    return a;
}

// map [0,q) to roughly (-q/2, q/2]
int centered(int a) {
    return a > Q / 2 ? a - Q : a;
}

// slow O(n^2) multiply, only here so we can check the NTT version
poly mul_schoolbook(const poly& a, const poly& b) {
    std::vector<long long> tmp(N, 0);
    for (int i = 0; i < N; i++) {
        for (int j = 0; j < N; j++) {
            long long p = (long long)a[i] * b[j];
            if (i + j < N) tmp[i + j] += p;
            else tmp[i + j - N] -= p;   // X^256 = -1
        }
    }
    poly res(N);
    for (int i = 0; i < N; i++) res[i] = modq(tmp[i]);
    return res;
}

// ---- NTT ----
// q has a 512th root of unity (1753) so X^256+1 splits completely
// and multiplication becomes pointwise after the transform

int zetas[256];
int inv256;

int power(long long base, int e) {
    long long r = 1;
    base %= Q;
    while (e) {
        if (e & 1) r = r * base % Q;
        base = base * base % Q;
        e >>= 1;
    }
    return r;
}

// reverse the lowest 8 bits
int bitrev8(int x) {
    int r = 0;
    for (int i = 0; i < 8; i++)
        if (x & (1 << i)) r |= 1 << (7 - i);
    return r;
}

void init_ntt() {
    for (int i = 0; i < 256; i++)
        zetas[i] = power(1753, bitrev8(i));
    inv256 = power(256, Q - 2);   // fermat inverse
}

// both inputs already in [0,q), so one compare is enough
int addq(int a, int b) {
    int r = a + b;
    if (r >= Q) r -= Q;
    return r;
}

int subq(int a, int b) {
    int r = a - b;
    if (r < 0) r += Q;
    return r;
}

void ntt(poly& f) {
    int k = 0;
    for (int len = 128; len >= 1; len >>= 1) {
        for (int start = 0; start < N; start += 2 * len) {
            long long z = zetas[++k];
            for (int j = start; j < start + len; j++) {
                int t = z * f[j + len] % Q;
                f[j + len] = subq(f[j], t);
                f[j] = addq(f[j], t);
            }
        }
    }
}

void invntt(poly& f) {
    int k = 256;
    for (int len = 1; len <= 128; len <<= 1) {
        for (int start = 0; start < N; start += 2 * len) {
            long long z = Q - zetas[--k];   // -zeta for the inverse
            for (int j = start; j < start + len; j++) {
                int t = f[j];
                f[j] = addq(t, f[j + len]);
                f[j + len] = z * subq(t, f[j + len]) % Q;
            }
        }
    }
    for (int& x : f) x = (long long)x * inv256 % Q;
}

poly mul(const poly& a, const poly& b) {
    poly x = a, y = b;
    ntt(x);
    ntt(y);
    for (int i = 0; i < N; i++)
        x[i] = (long long)x[i] * y[i] % Q;
    invntt(x);
    return x;
}

poly add(const poly& a, const poly& b) {
    poly r(N);
    for (int i = 0; i < N; i++) r[i] = modq(a[i] + b[i]);
    return r;
}

poly sub(const poly& a, const poly& b) {
    poly r(N);
    for (int i = 0; i < N; i++) r[i] = modq(a[i] - b[i]);
    return r;
}

// infinity norm
int norm(const poly& p) {
    int m = 0;
    for (int x : p) m = std::max(m, std::abs(centered(x)));
    return m;
}

// ---- sampling ----

poly uniform() {
    poly r(N);
    for (int i = 0; i < N; i++) r[i] = rng() % Q;
    return r;
}

// coeffs in [-ETA, ETA]
poly small() {
    poly r(N);
    for (int i = 0; i < N; i++)
        r[i] = modq((int)(rng() % (2 * ETA + 1)) - ETA);
    return r;
}

// masking poly, coeffs in (-G1, G1]
poly mask() {
    poly r(N);
    for (int i = 0; i < N; i++)
        r[i] = modq((int)(rng() % (2 * G1)) - (G1 - 1));
    return r;
}

// ---- rounding: r = r1 * 2*G2 + r0 ----

void decompose(int r, int& r1, int& r0) {
    r0 = r % (2 * G2);
    if (r0 > G2) r0 -= 2 * G2;
    if (r - r0 == Q - 1) {      // wraparound corner case
        r1 = 0;
        r0 -= 1;
    } else {
        r1 = (r - r0) / (2 * G2);
    }
}

poly highbits(const poly& p) {
    poly h(N);
    int r0;
    for (int i = 0; i < N; i++) decompose(p[i], h[i], r0);
    return h;
}

// biggest |r0| over the poly
int lowbits_norm(const poly& p) {
    int m = 0, r1, r0;
    for (int i = 0; i < N; i++) {
        decompose(p[i], r1, r0);
        m = std::max(m, std::abs(r0));
    }
    return m;
}

// ---- hash / challenge ----

// FNV-1a over msg and w1. real Dilithium uses SHAKE256, this is just a stand-in
uint64_t H(const uint8_t* msg, int len, const vec& w1) {
    uint64_t h = 14695981039346656037ULL;
    auto eat = [&](uint8_t b) { h = (h ^ b) * 1099511628211ULL; };
    for (int i = 0; i < len; i++) eat(msg[i]);
    for (const poly& p : w1)
        for (int x : p) {
            eat(x & 0xFF);
            eat(x >> 8);
        }
    return h;
}

// seed -> poly with exactly TAU coefficients of +-1, rest zero
poly challenge(uint64_t seed) {
    std::mt19937_64 g(seed);
    poly c(N, 0);
    for (int i = N - TAU; i < N; i++) {
        int j = g() % (i + 1);
        c[i] = c[j];
        c[j] = (g() & 1) ? 1 : Q - 1;
    }
    return c;
}

// ---- the scheme ----

std::vector<vec> A(K, vec(L));
vec t(K);
vec s1(L), s2(K);
int sign_iterations = 0;

vec matvec(const vec& y) {
    vec w(K, poly(N, 0));
    for (int i = 0; i < K; i++)
        for (int j = 0; j < L; j++)
            w[i] = add(w[i], mul(A[i][j], y[j]));
    return w;
}

void keygen() {
    for (int i = 0; i < K; i++)
        for (int j = 0; j < L; j++)
            A[i][j] = uniform();
    for (int j = 0; j < L; j++) s1[j] = small();
    for (int i = 0; i < K; i++) s2[i] = small();

    vec As1 = matvec(s1);
    for (int i = 0; i < K; i++)
        t[i] = add(As1[i], s2[i]);      // t = A*s1 + s2
}

// signature is (z, h), h being the seed of the challenge
void sign(const uint8_t* msg, int len, vec& z, uint64_t& h) {
    while (true) {
        sign_iterations++;

        vec y(L);
        for (int j = 0; j < L; j++) y[j] = mask();

        vec w = matvec(y);
        vec w1(K);
        for (int i = 0; i < K; i++) w1[i] = highbits(w[i]);

        h = H(msg, len, w1);
        poly c = challenge(h);

        bool ok = true;

        // z = y + c*s1, reject if it could leak s1
        for (int j = 0; j < L && ok; j++) {
            z[j] = add(y[j], mul(c, s1[j]));
            if (norm(z[j]) >= G1 - BETA) ok = false;
        }

        // w - c*s2 has to keep the same high bits as w
        for (int i = 0; i < K && ok; i++) {
            poly r = sub(w[i], mul(c, s2[i]));
            if (lowbits_norm(r) >= G2 - BETA) ok = false;
        }

        if (ok) return;     // else try again with a fresh y
    }
}

bool verify(const uint8_t* msg, int len, const vec& z, uint64_t h) {
    for (int j = 0; j < L; j++)
        if (norm(z[j]) >= G1 - BETA) return false;

    poly c = challenge(h);
    vec Az = matvec(z);
    vec w1(K);
    for (int i = 0; i < K; i++) {
        // A*z - c*t = A*y - c*s2, close enough to w
        w1[i] = highbits(sub(Az[i], mul(c, t[i])));
    }
    return H(msg, len, w1) == h;
}

// ---- benchmarking ----

// median cycle count over a bunch of runs
template <class F>
uint64_t cycles(F f, int runs = 101) {
    std::vector<uint64_t> c(runs);
    for (int i = 0; i < runs; i++) {
        uint64_t start = __rdtsc();
        f();
        c[i] = __rdtsc() - start;
    }
    std::sort(c.begin(), c.end());
    return c[runs / 2];
}

int main() {
    uint8_t msg[32] = "Hello Dilithium! 32-byte msg :)";
    const int LEN = 32;
    vec z(L);
    uint64_t h;

    init_ntt();

    // sanity check: NTT mul should match schoolbook
    bool same = true;
    for (int i = 0; i < 100; i++) {
        poly a = uniform(), b = uniform();
        if (mul(a, b) != mul_schoolbook(a, b)) same = false;
    }
    std::cout << "NTT mul == schoolbook mul: " << (same ? "YES" : "NO") << "\n";

    poly a = uniform(), b = uniform();
    std::cout << "one poly mul: schoolbook " << cycles([&] { mul_schoolbook(a, b); })
              << " cycles, NTT " << cycles([&] { mul(a, b); }) << " cycles\n\n";

    keygen();
    sign(msg, LEN, z, h);
    std::cout << "Valid signature  : " << (verify(msg, LEN, z, h) ? "ACCEPT" : "REJECT") << "\n";

    msg[0] ^= 1;    // flip a bit, should fail now
    std::cout << "Tampered message : " << (verify(msg, LEN, z, h) ? "ACCEPT" : "REJECT") << "\n\n";
    msg[0] ^= 1;

    uint64_t ck = cycles([&] { keygen(); });

    sign_iterations = 0;
    uint64_t cs = cycles([&] { sign(msg, LEN, z, h); });
    double avg_iter = sign_iterations / 101.0;

    uint64_t cv = cycles([&] { verify(msg, LEN, z, h); });

    std::cout << "          cycles      cpb (per 32-byte msg)\n";
    std::cout << "keygen : " << ck << "\t" << (double)ck / LEN << "\n";
    std::cout << "sign   : " << cs << "\t" << (double)cs / LEN << "\n";
    std::cout << "verify : " << cv << "\t" << (double)cv / LEN << "\n";
    std::cout << "\navg sign attempts (rejection sampling): " << avg_iter << "\n";
}
