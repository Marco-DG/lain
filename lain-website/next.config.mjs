/** @type {import('next').NextConfig} */
const nextConfig = {
    // The overview starts on the home page since 2026-12-09; the manual that /overview showed is /reference.
    async redirects() {
        return [
            { source: '/overview', destination: '/', permanent: false },
            { source: '/overview/modules/flat-namespace-and-c-names', destination: '/overview/modules/names-of-two-modules', permanent: true },
        ];
    },
};
export default nextConfig;
