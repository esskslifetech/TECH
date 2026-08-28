(define-derived-mode tech-mode prog-mode "TECH"
  "Major mode for TECH."
  (font-lock-add-keywords nil '(("\<\(DECL\|FUNC\|RETURN\|YIELD\|IF\|ELSE\|WHILE\|FLOW\|META\)\>" . font-lock-keyword-face))))
(add-to-list 'auto-mode-alist '("\.tech\'" . tech-mode))
(provide 'tech-mode)
