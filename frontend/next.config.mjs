/** @type {import('next').NextConfig} */
const nextConfig = {
  async rewrites() {
    return [
      {
        source: "/relay-api/:path*",
        destination: `${process.env.RELAY_API_URL || "http://127.0.0.1:8012"}/api/:path*`,
      },
    ];
  },
};

export default nextConfig;
