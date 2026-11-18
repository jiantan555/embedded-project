import type { Metadata } from "next";
import "./globals.css";

export const metadata: Metadata = {
  title: "จัดการตู้พัสดุ",
  description: "แดชบอร์ดจัดการตู้พัสดุ",
};

export default function RootLayout({ children }: Readonly<{ children: React.ReactNode }>) {
  return (
    <html lang="th">
      <body>{children}</body>
    </html>
  );
}
