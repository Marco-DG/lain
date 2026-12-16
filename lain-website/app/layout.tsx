import type { Metadata } from "next";
import { Special_Elite, VT323, Inter, Crimson_Pro, JetBrains_Mono } from "next/font/google";
import "./globals.css";

const crimsonPro = Crimson_Pro({
  subsets: ["latin"],
  variable: "--font-serif",
});

const specialElite = Special_Elite({
  weight: "400",
  subsets: ["latin"],
  variable: "--font-elite",
});

const vt323 = VT323({
  weight: "400",
  subsets: ["latin"],
  variable: "--font-vt",
});

// The code font of the blog posts ("JetBrains Mono" first in their stack), loaded here so it is the
// same for every visitor; the overview's listings use it through --font-code.
const jetbrains = JetBrains_Mono({
  subsets: ["latin"],
  variable: "--font-code",
});

const inter = Inter({
  subsets: ["latin"],
  variable: "--font-inter",
});

export const metadata: Metadata = {
  title: "Lain Programming Language",
  description: "A fast, memory-safe, deterministic, and highly syntactic language.",
};

export default function RootLayout({
  children,
}: Readonly<{
  children: React.ReactNode;
}>) {
  return (
    <html lang="en">
      <body className={`${inter.variable} ${specialElite.variable} ${vt323.variable} ${crimsonPro.variable} ${jetbrains.variable}`}>
        {children}
      </body>
    </html>
  );
}
