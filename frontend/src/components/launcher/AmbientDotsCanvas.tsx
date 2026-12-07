import { useEffect, useRef } from "react";

interface AmbientDotsCanvasProps {
  isDarkMode: boolean;
  containerRef: React.RefObject<HTMLDivElement | null>;
}

interface Dot {
  ox: number;
  oy: number;
  x: number;
  y: number;
  phase: number;
  r: number;
}

export function AmbientDotsCanvas({ isDarkMode, containerRef }: AmbientDotsCanvasProps) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const darkRef = useRef(isDarkMode);

  useEffect(() => {
    darkRef.current = isDarkMode;
  }, [isDarkMode]);

  useEffect(() => {
    const canvas = canvasRef.current;
    const container = containerRef.current;
    if (!canvas || !container) return;

    const ctx = canvas.getContext("2d");
    if (!ctx) return;

    let w = 0;
    let h = 0;
    let dots: Dot[] = [];
    let rafId = 0;
    const mouse = { x: -9999, y: -9999, active: false };

    const buildGrid = () => {
      const rect = container.getBoundingClientRect();
      const dpr = Math.min(window.devicePixelRatio || 1, 2);
      w = rect.width;
      h = rect.height;
      canvas.width = Math.floor(w * dpr);
      canvas.height = Math.floor(h * dpr);
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);

      dots = [];
      const spacing = 52;
      for (let x = 28; x < w; x += spacing) {
        for (let y = 28; y < h; y += spacing) {
          const ox = x + (Math.random() - 0.5) * 14;
          const oy = y + (Math.random() - 0.5) * 14;
          dots.push({
            ox,
            oy,
            x: ox,
            y: oy,
            phase: Math.random() * Math.PI * 2,
            r: 1.1 + Math.random() * 0.6,
          });
        }
      }
    };

    const handleMouseMove = (e: MouseEvent) => {
      const rect = container.getBoundingClientRect();
      mouse.x = e.clientX - rect.left;
      mouse.y = e.clientY - rect.top;
      mouse.active = true;
    };

    const handleMouseLeave = () => {
      mouse.active = false;
    };

    container.addEventListener("mousemove", handleMouseMove);
    container.addEventListener("mouseleave", handleMouseLeave);
    window.addEventListener("resize", buildGrid);
    buildGrid();

    const tick = (now: number) => {
      const t = now * 0.0012;
      ctx.clearRect(0, 0, w, h);

      const dark = darkRef.current;
      const rgb = dark ? "230, 186, 107" : "148, 88, 12";
      const baseAlpha = dark ? 0.11 : 0.26;
      const hoverBoost = dark ? 0.16 : 0.34;
      const radius = 150;

      for (let i = 0; i < dots.length; i++) {
        const d = dots[i];
        const breathX = Math.cos(t + d.phase) * 3.5;
        const breathY = Math.sin(t * 0.9 + d.phase) * 3.5;
        let tx = d.ox + breathX;
        let ty = d.oy + breathY;
        let alpha = baseAlpha;

        if (mouse.active) {
          const dx = mouse.x - d.ox;
          const dy = mouse.y - d.oy;
          const dist = Math.hypot(dx, dy);
          if (dist < radius && dist > 1) {
            const factor = 1 - dist / radius;
            const pull = factor * 14;
            tx += (dx / dist) * pull;
            ty += (dy / dist) * pull;
            alpha += factor * hoverBoost;
          }
        }

        d.x += (tx - d.x) * 0.08;
        d.y += (ty - d.y) * 0.08;

        ctx.beginPath();
        ctx.arc(d.x, d.y, d.r, 0, Math.PI * 2);
        ctx.fillStyle = `rgba(${rgb}, ${alpha.toFixed(3)})`;
        ctx.fill();
      }

      rafId = requestAnimationFrame(tick);
    };

    const startLoop = () => {
      if (rafId === 0) {
        rafId = requestAnimationFrame(tick);
      }
    };

    const stopLoop = () => {
      if (rafId !== 0) {
        cancelAnimationFrame(rafId);
        rafId = 0;
      }
    };

    const handleVisibilityChange = () => {
      if (document.hidden) {
        stopLoop();
      } else {
        startLoop();
      }
    };

    if (!document.hidden) {
      startLoop();
    }
    document.addEventListener("visibilitychange", handleVisibilityChange);

    return () => {
      document.removeEventListener("visibilitychange", handleVisibilityChange);
      stopLoop();
      container.removeEventListener("mousemove", handleMouseMove);
      container.removeEventListener("mouseleave", handleMouseLeave);
      window.removeEventListener("resize", buildGrid);
    };
  }, [containerRef]);

  return <canvas ref={canvasRef} className="launcher-dots-canvas" aria-hidden="true" />;
}
