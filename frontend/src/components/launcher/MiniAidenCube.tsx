import { useEffect, useRef, useState } from "react";

interface MiniAidenCubeProps {
  status: "online" | "booting" | "offline";
  version: string;
  onClick: () => void;
}

export function MiniAidenCube({ status, version, onClick }: MiniAidenCubeProps) {
  const [isBlinking, setIsBlinking] = useState(false);
  const [gazeX, setGazeX] = useState(0);
  const cubeRef = useRef<HTMLDivElement>(null);
  const blinkTimerRef = useRef<number | null>(null);

  const isOffline = status === "offline";

  const triggerBlink = () => {
    if (isOffline) return;
    setIsBlinking(true);
    if (blinkTimerRef.current) window.clearTimeout(blinkTimerRef.current);
    blinkTimerRef.current = window.setTimeout(() => {
      setIsBlinking(false);
    }, 140);
  };

  useEffect(() => {
    if (isOffline) {
      setGazeX(0);
      setIsBlinking(false);
      return;
    }

    let interval: number | null = null;
    const runIdleTick = () => {
      if (document.hidden || status !== "online") return;
      if (Math.random() < 0.7) {
        triggerBlink();
      }
      if (Math.random() < 0.55) {
        const offsets = [-3.5, 0, 3.5];
        setGazeX(offsets[Math.floor(Math.random() * offsets.length)]);
      }
    };
    const startInterval = () => {
      if (interval === null) {
        interval = window.setInterval(runIdleTick, 2800);
      }
    };
    const stopInterval = () => {
      if (interval !== null) {
        window.clearInterval(interval);
        interval = null;
      }
    };
    const handleVisibilityChange = () => {
      if (document.hidden) {
        stopInterval();
      } else {
        startInterval();
      }
    };

    if (!document.hidden) {
      startInterval();
    }
    document.addEventListener("visibilitychange", handleVisibilityChange);

    return () => {
      document.removeEventListener("visibilitychange", handleVisibilityChange);
      stopInterval();
      if (blinkTimerRef.current) window.clearTimeout(blinkTimerRef.current);
    };
  }, [status, isOffline]);

  const handleMouseMove = (e: React.MouseEvent<HTMLButtonElement>) => {
    if (isOffline || !cubeRef.current) return;
    const rect = cubeRef.current.getBoundingClientRect();
    const dx = Math.max(-4, Math.min(4, ((e.clientX - (rect.left + rect.width / 2)) / 24) * 4));
    setGazeX(Number(dx.toFixed(1)));
  };

  const handleMouseLeave = () => {
    setGazeX(0);
  };

  const handleClick = () => {
    triggerBlink();
    onClick();
  };

  const statusText =
    status === "online"
      ? `Online · v${version}`
      : status === "booting"
        ? "Booting..."
        : `Offline · v${version}`;

  return (
    <button
      type="button"
      className="launcher-cube-dock"
      onClick={handleClick}
      onMouseMove={handleMouseMove}
      onMouseLeave={handleMouseLeave}
      title="Open System status"
    >
      <div
        ref={cubeRef}
        className={`launcher-cube ${isBlinking ? "blinking" : ""} ${isOffline ? "sleeping" : ""}`}
      >
        <div
          className="launcher-cube-eyes"
          style={{ transform: `translateX(${isOffline ? 0 : gazeX}px)` }}
        >
          <span className="launcher-cube-eye" />
          <span className="launcher-cube-eye" />
        </div>
      </div>

      <div className="launcher-cube-meta">
        <div className="launcher-cube-title">AIDEN Assistant</div>
        <div className="launcher-cube-subtitle">
          <span className={`launcher-status-dot ${status}`} />
          <span>{statusText}</span>
        </div>
      </div>
    </button>
  );
}
