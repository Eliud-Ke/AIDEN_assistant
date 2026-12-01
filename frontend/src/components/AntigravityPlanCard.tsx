import React, { useState, useEffect } from "react";
import "./AntigravityPlanCard.css";

export interface AgyPlanStep {
  text: string;
  status: "active" | "done";
}

export interface AgyPlanJobState {
  planId: string;
  task: string;
  workingDir?: string;
  mode: "plan" | "revise";
  steps: AgyPlanStep[];
  elapsedSec: number;
}

interface AntigravityPlanCardProps {
  job: AgyPlanJobState;
  onStop: (planId: string) => void;
}

function formatElapsed(totalSec: number): string {
  const safe = Math.max(0, Math.floor(totalSec || 0));
  const mins = Math.floor(safe / 60);
  const secs = safe % 60;
  return `${String(mins).padStart(2, "0")}:${String(secs).padStart(2, "0")}`;
}

export const AntigravityPlanCard: React.FC<AntigravityPlanCardProps> = ({
  job,
  onStop,
}) => {
  const [isStopping, setIsStopping] = useState(false);

  useEffect(() => {
    setIsStopping(false);
  }, [job.planId]);

  const handleStopClick = (e: React.MouseEvent) => {
    e.stopPropagation();
    if (isStopping) return;
    setIsStopping(true);
    onStop(job.planId);
  };

  const visibleSteps = (job.steps || []).slice(-4);
  const statusTitle = isStopping
    ? "Stopping"
    : job.mode === "revise"
    ? "Revising plan"
    : "Planning";

  return (
    <div className="agy-plan-card-shell" aria-live="polite">
      <div className="agy-plan-card">
        <div className="agy-plan-header">
          <div className="agy-plan-left">
            <img
              src="/icons/antigravity.png"
              alt="Antigravity"
              className="agy-plan-brand-icon"
            />
            <svg
              className="agy-plan-radar-svg"
              viewBox="0 0 24 24"
              fill="none"
              stroke="currentColor"
              strokeWidth="2.1"
              strokeLinecap="round"
              strokeLinejoin="round"
              aria-hidden="true"
            >
              <circle cx="12" cy="12" r="9" />
              <polygon
                points="15.5 8.5 13.4 13.4 8.5 15.5 10.6 10.6 15.5 8.5"
                fill="currentColor"
                stroke="none"
              />
            </svg>
            <span className="agy-plan-title">{statusTitle}</span>
            <span className="agy-plan-tag">Read-only</span>
          </div>

          <div className="agy-plan-right">
            <span className="agy-plan-timer">{formatElapsed(job.elapsedSec)}</span>
            <button
              type="button"
              className="agy-plan-stop-btn"
              onClick={handleStopClick}
              disabled={isStopping}
              title="Stop Antigravity planning"
              aria-label="Stop Antigravity planning"
            >
              <span className="agy-plan-stop-sq" aria-hidden="true" />
              <span>{isStopping ? "Stopping" : "Stop"}</span>
            </button>
          </div>
        </div>

        {visibleSteps.length > 0 && (
          <div className="agy-plan-steps">
            {visibleSteps.map((step, idx) => {
              const isActive = step.status === "active";
              return (
                <div
                  key={`${idx}-${step.text}`}
                  className={`agy-plan-step ${isActive ? "is-active" : "is-done"}`}
                >
                  <span className="agy-plan-dot" aria-hidden="true" />
                  <span className="agy-plan-step-text">{step.text}</span>
                </div>
              );
            })}
          </div>
        )}
      </div>
    </div>
  );
};
