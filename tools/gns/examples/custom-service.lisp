;;;; SPDX-License-Identifier: MIT
;;;; Example: Defining a custom Genera Chaosnet + TCP service in GNS.
;;;;
;;;; Load alongside your site config or pass directly with --site:
;;;;   tools/gns/bin/gns --site tools/gns/examples/custom-service.lisp --tcp-offset 10000

(load (merge-pathnames "local-site.lisp" *load-truename*))

(defparameter *fortunes*
  #("Beware of the Garbage Collector."
    "A Lisp Machine is never late; it arrives precisely when it finishes GC."
    "40 bits ought to be enough for anybody."
    "Chaosnet: because 488 bytes per packet is all you need."))

(gns:define-service :my-fortune
  (:contact "FORTUNE" :tcp-port 1077)
  (:medium :byte-stream :charset :lispm)
  (stream request)
  (let ((quote (aref *fortunes* (random (length *fortunes*)))))
    (if (eq (gns.medium:request-transport request) :tcp)
        (gns.medium:write-ascii-line stream quote :crlf t)
        (progn
          (gns.medium:write-lispm-line stream quote)
          (gns.medium:stream-send-eof stream)))
    (gns.medium:stream-flush stream)))
